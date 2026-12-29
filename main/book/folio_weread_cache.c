#include "folio_weread_cache.h"
#include "folio_weread_paths.h"
#include "../folio_storage.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
// ESP FAT VFS has no symlinks or lstat; parent validation still walks each
// directory. Host tests retain lstat to reject symlinks explicitly.
#define cache_lstat stat
#else
#define cache_lstat lstat
#endif

#define CACHE_ROOT FOLIO_SD_ROOT "/.folio/weread"
#define BOOK_ROOT FOLIO_SD_ROOT "/books"
/* 2: the manifest grew past 512 chapter records. Version 1 manifests are
 * converted on read, so an upgrade keeps downloaded books and revisions. */
#define FORMAT 2u
/* Chapter versions are independent of the manifest. Version 3 has the same
 * markers as 2 but uses the preferred image source, not the first attribute. */
#define CHAPTER_PLAIN 1u
#define CHAPTER_RICH 2u
#define CHAPTER_IMAGE_SOURCES 3u
#define MANIFEST_MAGIC 0x314D5257u
#define CHAPTER_MAGIC 0x31435257u
#define POINTER_MAGIC 0x31505257u
#define RESUME_MAGIC 0x31525257u
#define HASH_INIT UINT64_C(14695981039346656037)
#define PATH_CAP 256
/* Two published chapter sets, one in progress, EPUB images and bookkeeping. */
#define BOOK_FILE_LIMIT (FOLIO_WEREAD_CHAPTER_LIMIT * 3u + 8192u + 32u)
#define WAIT_MS 500u
#define LOCK() do { if (!folio_storage_lock(WAIT_MS)) return fail(error, cap, "TF 卡正忙，请稍后重试。"); } while (0)

typedef struct {
    folio_weread_chapter_t chapter;
    uint64_t key, source_hash, text_hash;
    uint32_t source_size, text_size, kind, reserved;
} chapter_record_t;
typedef struct {
    uint32_t magic, version, sequence, count;
    uint64_t body_hash;
    uint32_t body_size, reserved;
    char book_id[64], title[128], author[128];
    uint64_t checksum;
    chapter_record_t* records;
    bool no_memory;
} manifest_t;
/* Version 1 manifests held at most 512 chapter records. They stay readable so
 * an upgrade does not discard downloaded books or their reading revisions. */
#define LEGACY_FORMAT 1u
#define LEGACY_CHAPTER_LIMIT 512
typedef struct {
    uint32_t magic, version, sequence, count;
    uint64_t body_hash;
    uint32_t body_size, reserved;
    char book_id[64], title[128], author[128];
    chapter_record_t records[LEGACY_CHAPTER_LIMIT];
    uint64_t checksum;
} legacy_manifest_t;
typedef struct {
    uint32_t magic, version, sequence, reserved;
    char book_id[64];
    uint64_t manifest_hash, checksum;
} pointer_t;
/* Resume checkpoints were full manifests: 119 KB rewritten and fsynced for
 * every chapter, plus two of them re-read. The compact form carries the same
 * fields for only the chapters that exist, so a 42-chapter book writes 10 KB
 * per checkpoint instead of 119 KB. Slot files in the old size are still read. */
typedef struct {
    uint32_t magic, version, sequence, count;
    uint64_t body_hash;
    uint32_t body_size, reserved;
    char book_id[64], title[128], author[128];
    uint64_t checksum;
} resume_header_t;
typedef struct {
    uint32_t magic, version, source_size, text_size;
    uint64_t source_hash, text_hash;
    uint32_t kind, reserved;
    uint64_t checksum;
} chapter_header_t;
_Static_assert(sizeof(chapter_record_t) == 232, "WeRead chapter record layout");
// On disk the fixed-width snapshots still include all unused record slots.
#define HEADER_BYTES offsetof(manifest_t, checksum)
#define SNAPSHOT_BYTES (HEADER_BYTES + sizeof(chapter_record_t) * FOLIO_WEREAD_CHAPTER_LIMIT + sizeof(uint64_t))
_Static_assert(HEADER_BYTES == 352 && HEADER_BYTES == offsetof(resume_header_t, checksum), "WeRead index header");
_Static_assert(SNAPSHOT_BYTES == 950632, "WeRead manifest layout");
_Static_assert(sizeof(legacy_manifest_t) == 119144, "WeRead legacy manifest layout");
_Static_assert(sizeof(pointer_t) == 96, "WeRead publication pointer layout");
_Static_assert(sizeof(chapter_header_t) == 48, "WeRead chapter header layout");
/* used_bytes tracks the book directory size so a chapter does not have to
 * opendir()/stat() every sibling file (twice) before every write. */
struct folio_weread_cache_writer {
    manifest_t manifest;
    int resume_slot;
    uint64_t used_bytes;
    bool images_only, media_counted, layout_invalidated;
    bool check_images[FOLIO_WEREAD_CHAPTER_LIMIT];
};
static bool writer_active;
extern bool folio_io_cancelled(void) __attribute__((weak));
extern bool folio_storage_cancelled(void) __attribute__((weak));

static bool cancelled(void) {
    return (folio_io_cancelled && folio_io_cancelled()) ||
           (folio_storage_cancelled && folio_storage_cancelled());
}
#ifdef ESP_PLATFORM
/* One tick is 10 ms, so yielding per block would dominate the write time.
 * Yield only when the last yield is old enough to matter for the UI. */
static void cooperate(void) {
    static int64_t next;
    int64_t now = esp_timer_get_time();
    if (now < next) return;
    next = now + 4000;
    vTaskDelay(1);
}
#else
static void cooperate(void) {}
#endif
static void* allocate(size_t n) {
#ifdef ESP_PLATFORM
    void* p = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return calloc(1, n);
}
static bool fail(char* error, size_t cap, const char* message) {
    if (error && cap) snprintf(error, cap, "%s", message);
    return false;
}
static void clear_error(char* error, size_t cap) { if (error && cap) *error = 0; }
static uint64_t hash_bytes(uint64_t hash, const void* bytes, size_t n) {
    const uint8_t* p = bytes;
    for (size_t i = 0; i < n; ++i) { hash ^= p[i]; hash *= UINT64_C(1099511628211); }
    return hash;
}
static uint64_t hash(const void* bytes, size_t n) { return hash_bytes(HASH_INIT, bytes, n); }
static bool id_valid(const char* id) {
    if (!id || !*id || strnlen(id, 64) >= 64) return false;
    for (; *id; ++id) if (!((*id >= 'a' && *id <= 'z') || (*id >= 'A' && *id <= 'Z') ||
        (*id >= '0' && *id <= '9') || *id == '_' || *id == '-')) return false;
    return true;
}
/* Strict Unicode scalars. No replacement characters are invented for invalid input. */
static bool scalar(const uint8_t* p, size_t n, uint32_t* cp, size_t* bytes) {
    if (!n) return false;
    uint32_t value = p[0], minimum = 0; size_t size = 1;
    if (value >= 0xC2 && value <= 0xDF) { value &= 31; minimum = 0x80; size = 2; }
    else if (value >= 0xE0 && value <= 0xEF) { value &= 15; minimum = 0x800; size = 3; }
    else if (value >= 0xF0 && value <= 0xF4) { value &= 7; minimum = 0x10000; size = 4; }
    else if (value >= 0x80) return false;
    if (n < size) return false;
    for (size_t i = 1; i < size; ++i) {
        if ((p[i] & 0xC0) != 0x80) return false;
        value = (value << 6) | (p[i] & 63);
    }
    if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF) || value == 0) return false;
    *cp = value; *bytes = size; return true;
}
static bool text_valid(const char* text, size_t cap, bool empty) {
    if (!text) return false;
    size_t n = strnlen(text, cap);
    if (n == cap || (!empty && !n)) return false;
    for (size_t i = 0; i < n;) {
        uint32_t cp; size_t size;
        if (!scalar((const uint8_t*)text + i, n - i, &cp, &size) || cp < 32 || cp == 127) return false;
        i += size;
    }
    return true;
}
static void copy_text(char* to, size_t cap, const char* from) {
    if (!to || !cap) return;
    size_t n = strlen(from); if (n >= cap) n = cap - 1;
    while (n && ((uint8_t)from[n] & 0xC0) == 0x80) --n;
    memcpy(to, from, n); to[n] = 0;
}
static bool directory(const char* path) {
    struct stat st;
    if (cache_lstat(path, &st) == 0) return S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode);
    return errno == ENOENT && mkdir(path, 0777) == 0;
}
static bool root_ready(void) {
    return directory(FOLIO_SD_ROOT) && directory(FOLIO_SD_ROOT "/.folio") &&
           directory(CACHE_ROOT) && directory(BOOK_ROOT);
}
static bool id_hex(const char* id, char hex[127]) {
    static const char digits[] = "0123456789abcdef";
    if (!id_valid(id)) return false;
    size_t i = 0;
    for (; id[i]; ++i) { hex[2 * i] = digits[(uint8_t)id[i] >> 4]; hex[2 * i + 1] = digits[(uint8_t)id[i] & 15]; }
    hex[2 * i] = 0;
    return true;
}
static bool book_dir(char out[PATH_CAP], const char* id) {
    char hex[127]; if (!id_hex(id, hex)) return false;
    int n = snprintf(out, PATH_CAP, CACHE_ROOT "/%s", hex);
    return n > 0 && n < PATH_CAP;
}
static bool book_path(char out[PATH_CAP], const char* id) {
    char hex[127]; if (!id_hex(id, hex)) return false;
    int n = snprintf(out, PATH_CAP, BOOK_ROOT "/wr-%s.wrb", hex);
    return n > 0 && n < PATH_CAP;
}
static bool named_path(char out[PATH_CAP], const char* id, const char* name) {
    char dir[PATH_CAP]; if (!book_dir(dir, id)) return false;
    int n = snprintf(out, PATH_CAP, "%s/%s", dir, name);
    return n > 0 && n < PATH_CAP;
}
static bool object_path(char out[PATH_CAP], const char* id, char type, uint64_t key) {
    const char* ext = type == 'c' ? "wrc" : type == 'm' ? "idx" : "txt";
    char name[32]; int n = snprintf(name, sizeof(name), "%c-%016llx.%s", type, (unsigned long long)key, ext);
    return key && n > 0 && n < (int)sizeof(name) && named_path(out, id, name);
}
static bool ordinary_file(const struct stat* st) {
    if (!S_ISREG(st->st_mode)) return false;
#ifndef ESP_PLATFORM
    if (st->st_nlink != 1) return false;
#endif
    return true;
}
static bool writable_path(const char* path) {
    if (!folio_storage_validate_parent(path, NULL, 0)) return false;
    struct stat st;
    if (cache_lstat(path, &st) == 0) return ordinary_file(&st);
    return errno == ENOENT;
}
static bool safe_file(const char* path, uint64_t expected) {
    struct stat st;
    return folio_storage_validate_parent(path, NULL, 0) && cache_lstat(path, &st) == 0 &&
           ordinary_file(&st) && st.st_size >= 0 && (uint64_t)st.st_size == expected;
}
static bool close_write(FILE* file, bool okay) {
    if (!file) return false;
    if (okay) okay = fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (fclose(file)) okay = false;
    return okay;
}
static bool read_exact(const char* path, void* data, size_t n) {
    if (!safe_file(path, n)) return false;
    FILE* f = fopen(path, "rb"); if (!f) return false;
    bool okay = fread(data, 1, n, f) == n && !ferror(f);
    if (fclose(f)) okay = false;
    return okay;
}
static bool stream_hash_check(FILE* f, uint32_t length, uint64_t* out, FILE* copy, bool* check_images) {
    /* Keep full-file verification, but amortize SD/stdio locking on large
     * books. A bounded PSRAM buffer does not grow the worker's 16 KiB stack. */
    uint8_t fallback[512];size_t capacity=length<16384u?length:16384u;
    uint8_t* allocated=capacity?allocate(capacity):NULL;
    uint8_t* bytes=allocated?allocated:fallback;
    if(!allocated)capacity=sizeof(fallback);
    uint64_t value=HASH_INIT;bool okay=true;
    unsigned prefix=0;
    while (length && okay) {
        if (cancelled()) {okay=false;break;}
        size_t n = length < capacity ? length : capacity;
        if (fread(bytes, 1, n, f) != n || (copy && fwrite(bytes, 1, n, copy) != n)) {okay=false;break;}
        // Reuse this pass to find <img>, <image> and <svg:image> candidates,
        // including tags split across blocks. Keep text-only resumes fast.
        if (check_images && !*check_images) {
            for (size_t i = 0; i < n; ++i) {
                uint8_t c = bytes[i];
                if (prefix == 2 && (c == 'm' || c == 'M')) { *check_images = true; break; }
                if (c == '<' || c == ':') prefix = 1;
                else prefix = prefix == 1 && (c == 'i' || c == 'I') ? 2 : 0;
            }
        }
        value = hash_bytes(value, bytes, n); length -= (uint32_t)n; cooperate();
    }
    okay=okay&&!ferror(f);free(allocated);
    if(okay)*out=value;
    return okay;
}
static bool stream_hash(FILE* f, uint32_t length, uint64_t* out, FILE* copy) {
    return stream_hash_check(f, length, out, copy, NULL);
}
static bool memory_transfer(FILE* f, uint8_t* bytes, size_t length, bool writing) {
    while (length) {
        if (cancelled()) return false;
        size_t n = length < 4096 ? length : 4096;
        if ((writing ? fwrite(bytes, 1, n, f) : fread(bytes, 1, n, f)) != n) return false;
        bytes += n; length -= n; cooperate();
    }
    return !ferror(f);
}
static bool file_hash(const char* path, uint32_t length, uint64_t expected) {
    if (!safe_file(path, length)) return false;
    FILE* f = fopen(path, "rb"); if (!f) return false;
    uint64_t h; bool okay = stream_hash(f, length, &h, NULL) && h == expected;
    if (fclose(f)) okay = false;
    return okay;
}
static bool manifest_valid(const manifest_t* m, const char* id) {
    if (m->magic != MANIFEST_MAGIC || m->version != FORMAT || m->reserved || !m->sequence ||
        m->count == 0 || m->count > FOLIO_WEREAD_CHAPTER_LIMIT ||
        !memchr(m->book_id, 0, sizeof(m->book_id)) || !id_valid(m->book_id) || strcmp(m->book_id, id) ||
        !text_valid(m->title, sizeof(m->title), false) || !text_valid(m->author, sizeof(m->author), true) ||
        m->body_size > FOLIO_WEREAD_BOOK_BYTES || !m->records) return false;
    uint64_t total = 0;
    for (size_t i = 0; i < m->count; ++i) {
        const chapter_record_t* r = &m->records[i];
        if (!memchr(r->chapter.uid, 0, 64) || !id_valid(r->chapter.uid) ||
            !text_valid(r->chapter.title, sizeof(r->chapter.title), false) ||
            (r->reserved & ~FOLIO_WEREAD_RECORD_IMAGES) || r->kind > 1 ||
            r->source_size > FOLIO_WEREAD_CHAPTER_BYTES || r->text_size > FOLIO_WEREAD_CHAPTER_BYTES) return false;
        for (size_t j = 0; j < i; ++j) if (!strcmp(r->chapter.uid, m->records[j].chapter.uid)) return false;
        if (!r->key && (r->source_hash || r->text_hash || r->source_size || r->text_size || r->kind)) return false;
        if (r->key && (!r->source_size || !r->source_hash || !r->text_hash)) return false;
        total += r->source_size + (uint64_t)r->text_size * 2;
    }
    return total <= FOLIO_WEREAD_BOOK_BYTES;
}
static void manifest_free(manifest_t* m) {
    if (m) free(m->records);
    free(m);
}

static void writer_free(folio_weread_cache_writer_t* w) {
    if (w) free(w->manifest.records);
    free(w);
}

static size_t record_bytes(const manifest_t* m) {
    return (size_t)m->count * sizeof(*m->records);
}

// Each zero byte in the unused slots multiplies the FNV hash by its prime.
static uint64_t snapshot_checksum(const manifest_t* m) {
    uint64_t digest = hash_bytes(hash(m, HEADER_BYTES), m->records, record_bytes(m));
    uint64_t factor = UINT64_C(1099511628211);
    for (size_t n = (FOLIO_WEREAD_CHAPTER_LIMIT - m->count) * sizeof(*m->records); n; n >>= 1) {
        if (n & 1) digest *= factor;
        factor *= factor;
    }
    return digest;
}

// Checkpoints put the checksum before the active records. Older checkpoints
// and published snapshots keep it after the fixed number of padded slots.
static bool read_index(FILE* f, uint64_t size, const char* id, uint64_t key, manifest_t* m) {
    if (fread(m, 1, HEADER_BYTES, f) != HEADER_BYTES || !m->count || m->count > FOLIO_WEREAD_CHAPTER_LIMIT)
        return false;
    bool resume = m->magic == RESUME_MAGIC && !key;
    bool legacy = !resume && m->version == LEGACY_FORMAT;
    if ((!resume && m->magic != MANIFEST_MAGIC) || (!legacy && m->version != FORMAT) ||
        (legacy && m->count > LEGACY_CHAPTER_LIMIT)) return false;
    size_t bytes = record_bytes(m);
    size_t expected = resume ? sizeof(resume_header_t) + bytes : legacy ? sizeof(legacy_manifest_t) : SNAPSHOT_BYTES;
    uint64_t stored = 0;
    if (size != expected || (resume && fread(&stored, 1, sizeof(stored), f) != sizeof(stored))) return false;
    free(m->records);
    m->records = allocate(bytes);
    if (!m->records) { m->no_memory = true; return false; }
    if (fread(m->records, 1, bytes, f) != bytes) return false;
    uint64_t digest = hash_bytes(hash(m, HEADER_BYTES), m->records, bytes);
    if (!resume) {
        size_t remaining = expected - HEADER_BYTES - bytes - sizeof(stored);
        uint8_t block[1024];
        while (remaining) {
            size_t n = remaining < sizeof(block) ? remaining : sizeof(block);
            if (cancelled() || fread(block, 1, n, f) != n) return false;
            digest = hash_bytes(digest, block, n);
            remaining -= n;
        }
        if (fread(&stored, 1, sizeof(stored), f) != sizeof(stored)) return false;
    }
    if (ferror(f) || stored != digest || (key && stored != key)) return false;
    m->magic = MANIFEST_MAGIC;
    m->version = FORMAT;
    m->checksum = (legacy || resume) ? snapshot_checksum(m) : stored;
    return manifest_valid(m, id);
}

static bool load_index(const char* path, const char* id, uint64_t key, manifest_t* m) {
    struct stat st;
    if (!folio_storage_validate_parent(path, NULL, 0) || cache_lstat(path, &st) || !ordinary_file(&st))
        return false;
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    bool okay = read_index(f, (uint64_t)st.st_size, id, key, m);
    return fclose(f) == 0 && okay;
}

static bool write_snapshot(FILE* f, const manifest_t* m) {
    static const uint8_t zeroes[4096];
    size_t bytes = record_bytes(m);
    if (fwrite(m, 1, HEADER_BYTES, f) != HEADER_BYTES || fwrite(m->records, 1, bytes, f) != bytes)
        return false;
    size_t left = (FOLIO_WEREAD_CHAPTER_LIMIT - m->count) * sizeof(*m->records);
    while (left) {
        size_t n = left < sizeof(zeroes) ? left : sizeof(zeroes);
        if (cancelled() || fwrite(zeroes, 1, n, f) != n) return false;
        left -= n;
    }
    return fwrite(&m->checksum, 1, sizeof(m->checksum), f) == sizeof(m->checksum);
}
static bool pointer_valid(const pointer_t* p, const char* id) {
    return p->magic == POINTER_MAGIC && (p->version == FORMAT || p->version == LEGACY_FORMAT) && p->sequence && !p->reserved &&
           memchr(p->book_id, 0, 64) && !strcmp(p->book_id, id) && p->manifest_hash &&
           hash(p, offsetof(pointer_t, checksum)) == p->checksum;
}
static void pointers(const char* id, pointer_t p[2]) {
    memset(p, 0, sizeof(pointer_t) * 2); char path[PATH_CAP]; struct stat st;
    if (!book_path(path, id)) return;
    char hidden[PATH_CAP];
    if (named_path(hidden,id,"entry.wrb") && cache_lstat(hidden,&st)==0) copy_text(path,sizeof(path),hidden);
    if (!folio_storage_validate_parent(path, NULL, 0) ||
        cache_lstat(path, &st) || !ordinary_file(&st) || st.st_size > (off_t)(sizeof(pointer_t) * 2)) return;
    FILE* f = fopen(path, "rb"); if (!f) return;
    for (size_t i = 0; i < 2; ++i) {
        if (fread(&p[i], 1, sizeof(p[i]), f) != sizeof(p[i]) || !pointer_valid(&p[i], id)) memset(&p[i], 0, sizeof(p[i]));
    }
    fclose(f);
}
static bool load_snapshot(const char* id, uint64_t key, manifest_t* m, bool verify_body) {
    char path[PATH_CAP];
    if (!key || !object_path(path, id, 'm', key) || !load_index(path, id, key, m) ||
        !m->body_size || !m->body_hash ||
        !object_path(path, id, 'b', m->body_hash)) return false;
    return verify_body ? file_hash(path, m->body_size, m->body_hash) : safe_file(path, m->body_size);
}
static bool load_published(const char* id, manifest_t* m, bool verify_body) {
    pointer_t p[2]; pointers(id, p);
    unsigned first = p[1].sequence > p[0].sequence ? 1 : 0;
    return (p[first].sequence && load_snapshot(id, p[first].manifest_hash, m, verify_body)) ||
           (!m->no_memory && p[1 - first].sequence && load_snapshot(id, p[1 - first].manifest_hash, m, verify_body));
}
static bool chapter_open(const manifest_t* m, const chapter_record_t* r, FILE** output, chapter_header_t* h) {
    char path[PATH_CAP]; *output = NULL;
    if (!r->key || !object_path(path, m->book_id, 'c', r->key) ||
        !safe_file(path, sizeof(*h) + (uint64_t)r->source_size + r->text_size)) return false;
    FILE* f = fopen(path, "rb"); if (!f) return false;
    bool okay = fread(h, 1, sizeof(*h), f) == sizeof(*h) && h->magic == CHAPTER_MAGIC &&
        h->version >= CHAPTER_PLAIN && h->version <= CHAPTER_IMAGE_SOURCES && !h->reserved && h->source_size == r->source_size && h->text_size == r->text_size &&
        h->source_hash == r->source_hash && h->text_hash == r->text_hash && h->kind == r->kind &&
        h->checksum == hash(h, offsetof(chapter_header_t, checksum));
    if (!okay) { fclose(f); return false; }
    *output = f; return true;
}
static bool read_all(int fd, void* buffer, size_t size) {
    uint8_t* p = buffer; size_t off = 0;
    while (off < size) {
        ssize_t n = read(fd, p + off, size - off);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}
/* fd variant used by the streaming exporter. A stdio FILE costs an
 * internal-heap buffer plus a lock semaphore for every open, and closing one
 * from the export worker double-released that state (tlsf_free assert inside
 * __bufio_close). A raw fd keeps the heap flat and closes exactly once. */
static bool chapter_open_fd(const manifest_t* m, const chapter_record_t* r, int* output, chapter_header_t* h) {
    char path[PATH_CAP]; *output = -1;
    if (!r->key || !object_path(path, m->book_id, 'c', r->key) ||
        !safe_file(path, sizeof(*h) + (uint64_t)r->source_size + r->text_size)) return false;
    int fd = open(path, O_RDONLY); if (fd < 0) return false;
    bool okay = read_all(fd, h, sizeof(*h)) && h->magic == CHAPTER_MAGIC &&
        h->version >= CHAPTER_PLAIN && h->version <= CHAPTER_IMAGE_SOURCES && !h->reserved && h->source_size == r->source_size && h->text_size == r->text_size &&
        h->source_hash == r->source_hash && h->text_hash == r->text_hash && h->kind == r->kind &&
        h->checksum == hash(h, offsetof(chapter_header_t, checksum));
    if (!okay) { close(fd); return false; }
    *output = fd; return true;
}
static bool chapter_verify_images(const manifest_t* m, const chapter_record_t* r, bool* check_images) {
    chapter_header_t h; FILE* f; uint64_t a, b;
    if (!chapter_open(m, r, &f, &h)) return false;
    bool okay = stream_hash_check(f, h.source_size, &a, NULL, check_images) && a == h.source_hash &&
                stream_hash(f, h.text_size, &b, NULL) && b == h.text_hash;
    if (fclose(f)) okay = false;
    return okay;
}
static bool chapter_verify(const manifest_t* m, const chapter_record_t* r) {
    return chapter_verify_images(m, r, NULL);
}

/* Retain source byte ranges, not a copy of every note. Anchor targets and
 * inline note attributes share the same bounded, on-demand text decoder. */
#define WR_NOTE_LIMIT 512u
typedef struct {
    folio_note_span_t refs[WR_NOTE_LIMIT];
    uint64_t fragments[WR_NOTE_LIMIT];
    size_t count;
    bool targets, note_icon;
    char tag[32], block[8];
    uint32_t body;
    uint64_t id;
    unsigned depth;
} wr_note_scan_t;

static uint64_t note_range(size_t start, size_t end) {
    return ((uint64_t)start << 32) | (uint32_t)(end - start);
}

/* Some editions print plain [1] marks followed by a separate notes block.
 * Observe the converted characters so inline span/sup tags and entities do
 * not change matching. Keep source ranges for popups and UTF-8 offsets for
 * taps. A new block closes the preceding group, even when numbers repeat. */
typedef struct {
    folio_note_span_t refs[WR_NOTE_LIMIT];
    uint16_t labels[WR_NOTE_LIMIT];
    size_t count, group;
    uint32_t source, start, local, body;
    uint32_t prefix[8];
    unsigned chars, image_digits, number, label;
    bool active, anchor, bracket, initial, eligible, prose, content;
} numbered_notes_t;

static void close_note_group(numbered_notes_t* notes) {
    size_t saved = notes->group;
    for (size_t i = saved; i < notes->count; ++i)
        if (notes->refs[i].key) notes->refs[saved++] = notes->refs[i];
    notes->count = notes->group = saved;
    notes->active = false;
}
static void finish_definition(numbered_notes_t* notes, uint32_t end) {
    if (notes->label && notes->content && end > notes->body) {
        for (size_t i = notes->group; i < notes->count; ++i)
            if (notes->labels[i] == notes->label && !notes->refs[i].key)
                notes->refs[i].key = note_range(notes->body, end);
    }
    notes->label = 0;
    notes->content = false;
}
static void numbered_char(numbered_notes_t* notes, uint32_t cp, uint32_t local, uint32_t end, bool linked) {
    if (notes->image_digits) { --notes->image_digits; return; }
    if (cp == 0x1e) notes->image_digits = 16;
    if (cp == '\n') {
        finish_definition(notes, notes->source);
        const uint32_t* p = notes->prefix;
        unsigned n = notes->chars;
        if (n >= 3 && n <= 8 && p[0] == 0x3010 && p[n-1] == 0x3011) {
            // Recognize only standalone bracketed note headings, including traditional variants.
            if ((p[1] == 0x6ce8 || p[1] == 0x8a3b) &&
                (n == 3 || (n == 4 && (p[2] == 0x91ca || p[2] == 0x91cb || p[2] == 0x89e3))))
                notes->active = true;
            else close_note_group(notes);
        }
        notes->chars = 0;
        notes->bracket = notes->prose = false;
        return;
    }
    if (cp <= 0x20 && cp != 0x1e) return;
    if (cp == 0xa0 || cp == 0x3000 || cp == 0x200b || cp == 0xfeff) return;
    if (notes->chars < 8) notes->prefix[notes->chars] = cp;
    bool first = notes->chars++ == 0;
    if (cp == '[' || cp == 0xff3b) {
        notes->bracket = true;
        notes->initial = first;
        notes->eligible = notes->prose && !linked && !notes->anchor;
        notes->start = notes->source;
        notes->local = local;
        notes->number = 0;
        return;
    }
    if (notes->bracket) {
        if (linked || notes->anchor) notes->eligible = false;
        if (cp >= 0xff10 && cp <= 0xff19) cp = cp - 0xff10 + '0';
        if (cp >= '0' && cp <= '9' && notes->number < 100 && (notes->number || cp != '0')) {
            notes->number = notes->number * 10 + cp - '0';
            return;
        }
        notes->bracket = false;
        if ((cp == ']' || cp == 0xff3d) && notes->number) {
            if (notes->active && (notes->initial || notes->number == notes->label + 1)) {
                finish_definition(notes, notes->start);
                notes->body = notes->start;
                notes->label = notes->number;
            } else if (!notes->active && notes->eligible && notes->count < WR_NOTE_LIMIT) {
                notes->labels[notes->count] = (uint16_t)notes->number;
                notes->refs[notes->count++] = (folio_note_span_t){notes->local, end, 0};
            }
            return;
        }
    }
    if (notes->active && !notes->label) close_note_group(notes);
    if (notes->label) notes->content = true;
    if (cp == 0x1e || (cp >= 0x3400 && cp <= 0x9fff) || (cp >= 0x20000 && cp <= 0x323af))
        notes->prose = true;
}
static void merge_numbered_notes(wr_note_scan_t* scan, numbered_notes_t* notes, uint32_t end) {
    finish_definition(notes, end);
    close_note_group(notes);
    size_t at = 0;
    for (size_t i = 0; i < notes->count && scan->count < WR_NOTE_LIMIT; ++i) {
        folio_note_span_t ref = notes->refs[i];
        while (at < scan->count && scan->refs[at].end <= ref.start) ++at;
        if (at < scan->count && ref.end > scan->refs[at].start) continue;
        memmove(scan->refs + at + 1, scan->refs + at, (scan->count - at) * sizeof(ref));
        scan->refs[at++] = ref;
        ++scan->count;
    }
}
static void scan_note_tag(wr_note_scan_t* scan, const char* name, bool closing, bool self,
                          const uint8_t* raw, size_t pos, size_t at, size_t end,
                          uint32_t before, uint32_t after) {
    if (scan->targets && (!strcmp(name, "p") || !strcmp(name, "li") ||
                          !strcmp(name, "aside") || !strcmp(name, "dd"))) {
        if (closing) scan->block[0] = 0;
        else if (!self) strcpy(scan->block, name);
    }
    if (closing) {
        if (!scan->depth || strcmp(scan->tag, name) || --scan->depth) return;
        if (scan->targets) {
            for (size_t i = 0; i < scan->count; ++i)
                if (scan->fragments[i] == scan->id && pos > scan->body)
                    scan->refs[i].key = note_range(scan->body, pos);
        } else {
            scan->refs[scan->count - 1].end = before;
        }
        return;
    }
    if (scan->depth) {
        if (!self && !strcmp(scan->tag, name)) ++scan->depth;
        if (scan->targets || scan->refs[scan->count - 1].key) return;
    } else if (!scan->targets && scan->count == WR_NOTE_LIMIT) return;
    bool hint = false;
    bool image = !strcmp(name, "img") || !strcmp(name, "image") || !strcmp(name, "svg:image");
    uint64_t body = 0, fragment = 0;
    while (at < end) {
        while (at < end && isspace(raw[at])) ++at;
        size_t key = at;
        while (at < end && (isalnum(raw[at]) || strchr("_:-", raw[at]))) ++at;
        if (at == key) break;
        size_t n = at - key;
        while (at < end && isspace(raw[at])) ++at;
        if (at == end || raw[at++] != '=') continue;
        while (at < end && isspace(raw[at])) ++at;
        if (at == end || (raw[at] != '"' && raw[at] != '\'')) break;
        uint8_t quote = raw[at++];
        size_t value = at;
        while (at < end && raw[at] != quote) ++at;
        if (at == end) break;
        size_t len = at++ - value;
        if (!len) continue;
#define NOTE_ATTR(a) (n == sizeof(a) - 1 && !strncasecmp((const char*)raw + key, a, n))
        if (scan->targets) {
            if (NOTE_ATTR("id") || (!strcmp(name, "a") && NOTE_ATTR("name"))) fragment = hash(raw + value, len);
        } else if (!strcmp(name, "a") && NOTE_ATTR("href") && len > 1 && raw[value] == '#') {
            fragment = hash(raw + value + 1, len - 1);
            hint |= folio_note_hint((const char*)raw + value, len);
        } else if (NOTE_ATTR("data-wr-footernote") || NOTE_ATTR("data-wr-footnote") || NOTE_ATTR("data-footnote")) {
            body = note_range(value, value + len);
        } else if (NOTE_ATTR("class") || NOTE_ATTR("role") || NOTE_ATTR("epub:type") ||
                   (image && (NOTE_ATTR("src") || NOTE_ATTR("alt")))) {
            hint |= folio_note_hint((const char*)raw + value, len);
        }
#undef NOTE_ATTR
    }
    if (scan->depth) {
        /* A direct note on an inner span or icon takes precedence over the
         * wrapping link, which need not have a separate target. */
        scan->note_icon |= hint;
        if (body || (image && !scan->note_icon)) {
            scan->fragments[scan->count - 1] = 0;
            scan->refs[scan->count - 1].key = body;
        }
        return;
    }
    if (scan->targets) {
        bool anchored = !strcmp(name, "a") && scan->block[0];
        if (!fragment || (self && !anchored)) return;
        size_t i = 0;
        while (i < scan->count && scan->fragments[i] != fragment) ++i;
        if (i == scan->count) return;
        scan->body = (uint32_t)end;
        scan->id = fragment;
        if (anchored) {
            strcpy(scan->tag, scan->block);
            scan->depth = 1;
            return;
        }
    } else {
        if (!body && !fragment) return;
        scan->note_icon = hint;
        scan->fragments[scan->count] = body ? 0 : fragment;
        scan->refs[scan->count++] = (folio_note_span_t){before, after, body};
    }
    if (!self && !image) {
        strcpy(scan->tag, name);
        scan->depth = 1;
    }
}

/* The converter is also the mapping engine. Each emitted scalar carries the
 * original UTF-16 position of its source token. No source-byte/local-byte
 * proportional scaling exists. Block separators belong to the actual tag's
 * opening '<'; source tokens that emit nothing deliberately cannot map. */
typedef struct {
    FILE* write; FILE* compare;
    uint8_t* compare_buffer;
    size_t compare_at, compare_used;
    uint32_t compare_left;
    uint32_t output_size, target, result;
    uint64_t output_hash;
    bool map, reverse, found, last_newline;
    bool rich_text,has_markup;
    bool legacy_images, extended_images;
    folio_wr_image_visitor_t visit_image;
    void* image_context;
    wr_note_scan_t* notes;
    numbered_notes_t* numbered;
    char* text;
    size_t text_cap, text_used;
    bool text_full;
} sink_t;
static sink_t chapter_sink(const chapter_header_t* h) {
    return (sink_t){.rich_text = h->version >= CHAPTER_RICH,
                    .legacy_images = h->version < CHAPTER_IMAGE_SOURCES};
}
static bool emit(sink_t* s, uint32_t cp, uint32_t native) {
    uint8_t b[4]; size_t n;
    if (cp < 0x80) { b[0] = (uint8_t)cp; n = 1; }
    else if (cp < 0x800) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 63); n = 2; }
    else if (cp < 0x10000) { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 63); b[2] = 0x80 | (cp & 63); n = 3; }
    else { b[0] = 0xF0 | (cp >> 18); b[1] = 0x80 | ((cp >> 12) & 63); b[2] = 0x80 | ((cp >> 6) & 63); b[3] = 0x80 | (cp & 63); n = 4; }
    if (s->output_size > FOLIO_WEREAD_CHAPTER_BYTES - n) return false;
    if (s->numbered) numbered_char(s->numbered, cp, s->output_size, s->output_size + n, s->notes->depth != 0);
    if (s->map && !s->found && (s->reverse ? native : s->output_size) == s->target) {
        s->result = s->reverse ? s->output_size : native; s->found = true;
    }
    if (s->text && !s->text_full) {
        if (s->text_used + (cp == 0x1e ? 17 : n) < s->text_cap) {
            memcpy(s->text + s->text_used, b, n);
            s->text_used += n; s->text[s->text_used] = 0;
        } else s->text_full = true;
    }
    if (s->write && fwrite(b, 1, n, s->write) != n) return false;
    if (s->compare) {
        /* Read converted text in blocks rather than locking a FILE for every
         * Unicode scalar. Every byte is still compared, including past target. */
        if(!s->compare_buffer)return false;
        size_t at=0;
        while(at<n){
            if(s->compare_at==s->compare_used){
                size_t want=s->compare_left<4096u?s->compare_left:4096u;
                if(!want || fread(s->compare_buffer,1,want,s->compare)!=want)return false;
                s->compare_at=0;s->compare_used=want;s->compare_left-=(uint32_t)want;
            }
            size_t take=s->compare_used-s->compare_at;if(take>n-at)take=n-at;
            if(memcmp(b+at,s->compare_buffer+s->compare_at,take))return false;
            s->compare_at+=take;at+=take;
        }
    }
    s->output_hash = hash_bytes(s->output_hash, b, n); s->output_size += (uint32_t)n;
    s->last_newline = cp == '\n'; return true;
}
static bool newline(sink_t* s, uint32_t native) { return !s->output_size || s->last_newline || emit(s, '\n', native); }
static bool block_tag(const char* tag) {
    const char* names[] = {"p", "div", "br", "hr", "li", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "tr", "section", "article", "pre"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) if (!strcmp(tag, names[i])) return true;
    return false;
}
static bool skipped_tag(const char* tag) { return !strcmp(tag, "head") || !strcmp(tag, "script") || !strcmp(tag, "style"); }
static bool entity(const uint8_t* p, size_t n, uint32_t* cp) {
    if (n > 16 || n < 2 || p[n - 1] != ';') return false;
    if (*p == '#') {
        unsigned base = 10; size_t i = 1; uint32_t value = 0;
        if (i < n - 1 && (p[i] == 'x' || p[i] == 'X')) { base = 16; ++i; }
        if (i == n - 1) return false;
        for (; i < n - 1; ++i) {
            unsigned d = p[i] >= '0' && p[i] <= '9' ? p[i] - '0' :
                p[i] >= 'a' && p[i] <= 'f' ? p[i] - 'a' + 10 : p[i] >= 'A' && p[i] <= 'F' ? p[i] - 'A' + 10 : 99;
            if (d >= base || value > (0x10FFFFu - d) / base) return false;
            value = value * base + d;
        }
        if (!value || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF) ||
            (value < 32 && value != 9 && value != 10 && value != 13)) return false;
        *cp = value; return true;
    }
    static const struct { const char* name; uint32_t cp; } entities[] = {
        {"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"quot;", '"'}, {"apos;", '\''},
        {"nbsp;", 0xA0}, {"shy;", 0xAD}, {"ensp;", 0x2002}, {"emsp;", 0x2003},
        {"thinsp;", 0x2009}, {"ndash;", 0x2013}, {"mdash;", 0x2014}, {"lsquo;", 0x2018},
        {"rsquo;", 0x2019}, {"ldquo;", 0x201C}, {"rdquo;", 0x201D}, {"hellip;", 0x2026},
        {"middot;", 0xB7}, {"copy;", 0xA9}, {"reg;", 0xAE}, {"bull;", 0x2022}
    };
    for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i)
        if (strlen(entities[i].name) == n && !memcmp(p, entities[i].name, n)) { *cp = entities[i].cp; return true; }
    return false;
}
#ifdef ESP_PLATFORM
static void convert_fail(size_t pos, size_t size, const uint8_t* raw, uint32_t kind, int reason) {
    static const char hex[] = "0123456789abcdef";
    char before[3 * 16 + 1], after[3 * 16 + 1];
    size_t lo = pos > 16 ? 16 : pos, hi = size - pos > 16 ? 16 : size - pos, n = 0;
    before[0] = after[0] = 0;
    for (size_t i = 0; i < lo; ++i) { before[n++] = hex[raw[pos - lo + i] >> 4]; before[n++] = hex[raw[pos - lo + i] & 15]; }
    before[n] = 0; n = 0;
    for (size_t i = 0; i < hi; ++i) { after[n++] = hex[raw[pos + i] >> 4]; after[n++] = hex[raw[pos + i] & 15]; }
    after[n] = 0;
    ESP_LOGW("folio_wr_cache", "convert failed: reason=%d kind=%u pos=%u/%u before=%s after=%s",
        reason, (unsigned)kind, (unsigned)pos, (unsigned)size, before, after);
}
#define CONVERT_FAIL(n) (convert_fail(pos, size, raw, kind, n), false)
#else
#define CONVERT_FAIL(n) false
#endif
static unsigned image_attribute(const uint8_t* attr, size_t length, bool legacy) {
    static const char* const names[] = {
        "src", "href", "xlink:href", "data-src", "data-original", "data-wr-src", "data-lazy-src"
    };
    size_t count = legacy ? 4 : sizeof(names) / sizeof(names[0]);
    for (size_t i = 0; i < count; ++i)
        if (strlen(names[i]) == length && !strncasecmp((const char*)attr, names[i], length))
            return i < 3 || legacy ? 1 : 2;
    return 0;
}
static size_t image_source(sink_t* sink, const uint8_t* raw, size_t at, size_t end, bool legacy, char url[2048]) {
    // Lazy-loaded images commonly put a shared placeholder in src. Resolve
    // attributes first, then use the same URL for both the marker and download.
    size_t selected = 0, size = 0;
    unsigned priority = 0;
    while (at < end) {
        while (at < end && isspace(raw[at])) ++at;
        size_t name = at;
        while (at < end && (isalnum(raw[at]) || strchr("_:-", raw[at]))) ++at;
        if (at == name) break;
        unsigned rank = image_attribute(raw + name, at - name, legacy);
        while (at < end && isspace(raw[at])) ++at;
        if (at >= end || raw[at] != '=') continue;
        ++at;
        while (at < end && isspace(raw[at])) ++at;
        if (at >= end) break;
        uint8_t quote = raw[at] == '\'' || raw[at] == '"' ? raw[at++] : 0;
        if (!quote && legacy) break;
        size_t start = at;
        if (quote) {
            while (at < end && raw[at] != quote) ++at;
        } else {
            sink->extended_images = true;
            while (at < end && !isspace(raw[at]) && raw[at] != '>' &&
                   !(raw[at] == '/' && at + 1 < end && raw[at + 1] == '>')) ++at;
        }
        size_t n = at - start;
        if (quote) ++at;
        if (rank <= priority || !n || n >= (legacy ? 768u : 2048u)) continue;
        if (!legacy) {
            size_t original = n;
            while (n && isspace(raw[start])) { ++start; --n; }
            while (n && isspace(raw[start + n - 1])) --n;
            if (!n || n != original || n >= 768 || rank > 1) sink->extended_images = true;
            if (!n) continue;
        }
        if (n >= 5 && !memcmp(raw + start, "data:", 5)) continue;
        selected = start; size = n; priority = rank;
        if (legacy || rank == 2) break;
    }
    if (!priority) return 0;
    size_t used = 0;
    for (size_t i = 0; i < size; ++i) {
        if (i + 5 <= size && !memcmp(raw + selected + i, "&amp;", 5)) { url[used++] = '&'; i += 4; }
        else url[used++] = (char)raw[selected+i];
    }
    url[used] = 0;
    return used;
}
static bool image_tag(sink_t* sink, const uint8_t* raw, size_t at, size_t end, uint32_t native) {
    char url[2048], key[17];
    size_t used = image_source(sink, raw, at, end, sink->legacy_images, url);
    if (!used) {
        // An old chapter without a marker cannot acquire one in a read-only repair.
        return !(sink->legacy_images && sink->visit_image && image_source(sink, raw, at, end, false, url));
    }
    snprintf(key, sizeof(key), "%016llx", (unsigned long long)hash(url, used));
    // Keep the old on-card marker and offsets, but request the real lazy URL.
    if (sink->legacy_images && sink->visit_image && !image_source(sink, raw, at, end, false, url)) return false;
    sink->has_markup = true;
    if (sink->visit_image && !sink->visit_image(sink->image_context, url, key)) return false;
    if (!sink->rich_text) return true;
    // Only the record separator maps to the source tag. The hex ID is internal.
    if (!emit(sink, 0x1e, native)) return false;
    bool map = sink->map;
    sink->map = false;
    for (size_t i = 0; i < 16; ++i) if (!emit(sink, (unsigned char)key[i], native)) return false;
    sink->map = map;
    return true;
}
static bool convert(const uint8_t* raw, size_t size, uint32_t kind, sink_t* sink) {
    size_t pos = 0, checkpoint = 0; uint32_t native = 0;
    unsigned skip_depth = 0; char skip_name[32] = {0}; bool previous_cr = false;
    sink->output_hash = HASH_INIT;
    while (pos < size) {
        if (sink->numbered) sink->numbered->source = (uint32_t)pos;
        if (pos >= checkpoint) { if (cancelled()) { return CONVERT_FAIL(1); } cooperate(); checkpoint = pos + 4096; }
        uint32_t cp; size_t width;
        if (!scalar(raw + pos, size - pos, &cp, &width) || (cp < 32 && cp != 9 && cp != 10 && cp != 13)) { return CONVERT_FAIL(2); }
        uint32_t start = native;
        if (kind == FOLIO_WEREAD_XHTML && cp == '<') {
            // CDATA is legal XML. Inside <style>/<script>/<head> the payload is not
            // reading text, so skip it; elsewhere it is literal character data and
            // must be emitted instead of losing the whole chapter.
            if (size - pos >= 9 && !memcmp(raw + pos, "<![CDATA[", 9)) {
                size_t end = pos + 9;
                while (end + 2 < size && memcmp(raw + end, "]]>", 3)) {
                    if (end - pos > 65536) { return CONVERT_FAIL(3); }
                    ++end;
                }
                if (end + 2 >= size) { return CONVERT_FAIL(3); }
                const size_t open_end = pos + 9, close_start = end, limit = end + 3;
                while (pos < limit) {
                    if (!scalar(raw + pos, limit - pos, &cp, &width)) { return CONVERT_FAIL(11); }
                    bool text = pos >= open_end && pos < close_start;
                    if (text && !skip_depth && !(cp == '\n' && previous_cr) &&
                        !emit(sink, cp == '\r' ? '\n' : cp, start)) { return CONVERT_FAIL(14); }
                    if (text) { previous_cr = cp == '\r'; }
                    native += cp > 0xFFFF ? 2 : 1; pos += width;
                }
                previous_cr = false; continue;
            }
            size_t end = pos + 1; uint8_t quote = 0; bool comment = size - pos >= 4 && !memcmp(raw + pos, "<!--", 4);
            if (comment) {
                end = pos + 4;
                while (end + 2 < size && memcmp(raw + end, "-->", 3)) ++end;
                if (end + 2 >= size) { return CONVERT_FAIL(4); }
                end += 3;
            } else {
                while (end < size) {
                    uint8_t ch = raw[end++];
                    if (quote) { if (ch == quote) quote = 0; }
                    else if (ch == '\'' || ch == '"') quote = ch;
                    else if (ch == '>') break;
                }
                if (end > size || raw[end - 1] != '>' || quote) { return CONVERT_FAIL(5); }
            }
            if (end - pos > 8192) { return CONVERT_FAIL(6); }
            if (!comment && raw[pos + 1] != '!' && raw[pos + 1] != '?') {
                size_t at = pos + 1; bool closing = raw[at] == '/'; if (closing) ++at;
                char name[32] = {0}; size_t nn = 0;
                while (at < end && (isalnum(raw[at]) || raw[at] == ':' || raw[at] == '-')) {
                    if (nn + 1 >= sizeof(name)) { return CONVERT_FAIL(7); }
                    name[nn++] = (char)tolower(raw[at++]);
                }
                if (!nn || (raw[at] != '>' && raw[at] != '/' && !isspace(raw[at]))) { return CONVERT_FAIL(8); }
                bool self = end >= 2 && raw[end - 2] == '/';
                bool inspect_note = sink->notes && !skip_depth && !skipped_tag(name);
                if (sink->numbered && inspect_note && !self && !strcmp(name, "a"))
                    sink->numbered->anchor = !closing;
                uint32_t before = sink->output_size;
                if (skip_depth) {
                    if (!strcmp(name, skip_name)) {
                        if (closing) --skip_depth;
                        else if (!self && ++skip_depth > 64) { return CONVERT_FAIL(9); }
                    }
                } else if (!closing && !self && skipped_tag(name)) {
                    skip_depth = 1; memcpy(skip_name, name, sizeof(name));
                } else if (!closing && (!strcmp(name,"img") || !strcmp(name,"image") || !strcmp(name,"svg:image"))) {
                    if(!image_tag(sink,raw,at,end,start))return false;
                } else if (block_tag(name)) {
                    if(!newline(sink,start))return CONVERT_FAIL(10);
                    if(!closing && !self && name[0]=='h' && name[1]>='1' && name[1]<='6' && !name[2]){
                        sink->has_markup=true;
                        if(sink->rich_text && !sink->text && !emit(sink,0x1d,start))return false;
                    }
                }
                if (inspect_note) scan_note_tag(sink->notes, name, closing, self, raw, pos, at, end, before, sink->output_size);
            }
            while (pos < end) {
                if (!scalar(raw + pos, end - pos, &cp, &width)) { return CONVERT_FAIL(11); }
                native += cp > 0xFFFF ? 2 : 1; pos += width;
            }
            previous_cr = false; continue;
        }
        if (kind == FOLIO_WEREAD_XHTML && cp == '&' && !skip_depth) {
            size_t end = pos + 1;
            while (end < size && end - pos <= 17 && raw[end] != ';') ++end;
            if (end >= size || raw[end] != ';' || !entity(raw + pos + 1, end - pos, &cp)) { return CONVERT_FAIL(12); }
            if (!emit(sink, cp, start)) { return CONVERT_FAIL(13); }
            native += (uint32_t)(end + 1 - pos); pos = end + 1; previous_cr = false; continue;
        }
        if (!skip_depth && !(pos == 0 && cp == 0xFEFF)) {
            if (!(cp == '\n' && previous_cr) && !emit(sink, cp == '\r' ? '\n' : cp, start)) { return CONVERT_FAIL(14); }
        }
        previous_cr = cp == '\r'; native += cp > 0xFFFF ? 2 : 1; pos += width;
    }
    if (skip_depth) { return CONVERT_FAIL(15); }
    if (sink->map && !sink->found && (sink->reverse ? native : sink->output_size) == sink->target) {
        sink->result = sink->reverse ? sink->output_size : native; sink->found = true;
    }
    return !sink->compare || !ferror(sink->compare);
}

static bool resume_path(char path[PATH_CAP], const char* id, unsigned slot) {
    char name[32]; int n = snprintf(name, sizeof(name), "resume%u.bin", slot);
    return n > 0 && n < (int)sizeof(name) && named_path(path, id, name);
}
static bool referenced(const manifest_t* m, char type, uint64_t key) {
    if (!m) return false;
    if (type == 'm') return m->checksum == key;
    if (type == 'b') return m->body_hash == key;
    for (size_t i = 0; i < m->count; ++i) if (m->records[i].key == key) return true;
    return false;
}
static bool object_name(const char* name, char* type, uint64_t* key) {
    size_t n = strlen(name);
    if (n != 22 || name[1] != '-' || name[18] != '.') return false;
    if ((name[0] == 'c' && strcmp(name + 19, "wrc")) ||
        (name[0] == 'm' && strcmp(name + 19, "idx")) ||
        (name[0] == 'b' && strcmp(name + 19, "txt")) ||
        (name[0] != 'c' && name[0] != 'm' && name[0] != 'b')) return false;
    uint64_t h = 0;
    for (size_t i = 2; i < 18; ++i) {
        unsigned d = name[i] >= '0' && name[i] <= '9' ? name[i] - '0' :
            name[i] >= 'a' && name[i] <= 'f' ? name[i] - 'a' + 10 : 99;
        if (d > 15) return false;
        h = (h << 4) | d;
    }
    *type = name[0]; *key = h; return h != 0;
}
/* Retain both published pointer targets, plus the current resumable job. A
 * torn new pointer or checkpoint can therefore still use its predecessor. */
static bool collect(const manifest_t* current) {
    pointer_t p[2]; pointers(current->book_id, p);
    manifest_t* old[2] = {NULL, NULL}; bool okay = true;
    for (size_t i = 0; i < 2; ++i) if (p[i].sequence) {
        old[i] = allocate(sizeof(manifest_t));
        if (!old[i]) { okay = false; break; }
        if (!load_snapshot(current->book_id, p[i].manifest_hash, old[i], false)) {
            if (old[i]->no_memory) okay = false;
            manifest_free(old[i]); old[i] = NULL;
        } else {
            // Preserve the actual file name when a legacy revision was upgraded.
            old[i]->checksum = p[i].manifest_hash;
        }
    }
    char dirpath[PATH_CAP]; DIR* dir = NULL;
    if (okay && book_dir(dirpath, current->book_id)) dir = opendir(dirpath);
    if (!dir) okay = false;
    struct dirent* entry; unsigned count = 0;
    while (okay && (entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        if (++count > BOOK_FILE_LIMIT || cancelled()) { okay = false; break; }
        char type; uint64_t key;
        bool removable = !strcmp(entry->d_name, "chapter.part") || !strcmp(entry->d_name, "body.part") ||
                         !strcmp(entry->d_name, "manifest.part");
        if (object_name(entry->d_name, &type, &key)) removable = !referenced(current, type, key) &&
            !referenced(old[0], type, key) && !referenced(old[1], type, key);
        if (removable) {
            char path[PATH_CAP]; int n = snprintf(path, sizeof(path), "%s/%s", dirpath, entry->d_name);
            if (n <= 0 || n >= (int)sizeof(path) || !folio_storage_validate_parent(path, NULL, 0) || unlink(path)) okay = false;
        }
        if (!(count % 32)) cooperate();
    }
    if (dir) closedir(dir);
    manifest_free(old[0]); manifest_free(old[1]); return okay;
}
static bool usage(const char* id, uint64_t* out) {
    char root[PATH_CAP]; if (!book_dir(root, id)) return false;
    DIR* dir = opendir(root); if (!dir) return false;
    uint64_t total = 0; unsigned count = 0; bool okay = true; struct dirent* item;
    while ((item = readdir(dir)) != NULL) {
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, "..")) continue;
        char path[PATH_CAP]; struct stat st;
        int n = snprintf(path, sizeof(path), "%s/%s", root, item->d_name);
        if (++count > BOOK_FILE_LIMIT || n <= 0 || n >= (int)sizeof(path) || cache_lstat(path, &st) ||
            !S_ISREG(st.st_mode) || st.st_size < 0 || cancelled()) { okay = false; break; }
        total += (uint64_t)st.st_size;
    }
    closedir(dir); *out = total; return okay;
}
static bool quota(const char* id, uint64_t additional) {
    uint64_t total = 0;
    return usage(id, &total) && total + additional <= FOLIO_WEREAD_BOOK_BYTES;
}
size_t folio_weread_cache_media_room(folio_weread_cache_writer_t* w) {
    if (!w || cancelled()) return 0;
    // The exclusive writer accounts for new images. Recount once per phase,
    // not once per illustrated chapter on a directory with thousands of files.
    if (!w->media_counted) {
        if (!usage(w->manifest.book_id, &w->used_bytes)) return 0;
        w->media_counted = true;
    }
    // Do not let optional illustrations consume the pending text snapshot.
    uint64_t used = w->used_bytes;
    if (!w->images_only) {
        used += SNAPSHOT_BYTES;
        for (size_t i=0; i<w->manifest.count; ++i)
            if (w->manifest.records[i].text_size) used += w->manifest.records[i].text_size + 1u;
    }
    return used >= FOLIO_WEREAD_BOOK_BYTES ? 0 : (size_t)(FOLIO_WEREAD_BOOK_BYTES-used);
}
void folio_weread_cache_media_added(folio_weread_cache_writer_t* w, size_t bytes) {
    if (w) w->used_bytes += bytes;
}
static uint64_t resume_bytes(const manifest_t* m) {
    return sizeof(resume_header_t) + (uint64_t)m->count * sizeof(chapter_record_t);
}
static bool write_resume(const char* path, const manifest_t* m) {
    resume_header_t h; memset(&h, 0, sizeof(h));
    h.magic = RESUME_MAGIC; h.version = FORMAT; h.sequence = m->sequence; h.count = m->count;
    h.body_hash = m->body_hash; h.body_size = m->body_size;
    memcpy(h.book_id, m->book_id, sizeof(h.book_id));
    memcpy(h.title, m->title, sizeof(h.title));
    memcpy(h.author, m->author, sizeof(h.author));
    uint64_t digest = hash_bytes(hash(&h, offsetof(resume_header_t, checksum)), m->records,
                                 (size_t)m->count * sizeof(chapter_record_t));
    h.checksum = digest;
    FILE* f = fopen(path, "wb");
    bool okay = f && fwrite(&h, 1, sizeof(h), f) == sizeof(h) &&
                fwrite(m->records, sizeof(chapter_record_t), m->count, f) == m->count;
    return close_write(f, okay);
}
static bool checkpoint(folio_weread_cache_writer_t* w) {
    if (w->manifest.sequence == UINT32_MAX) return false;
    char path[PATH_CAP]; unsigned slot = w->resume_slot == 0 ? 1 : 0;
    if (!resume_path(path, w->manifest.book_id, slot) || !writable_path(path)) return false;
    struct stat st;
    uint64_t old_size = cache_lstat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
    if (old_size > w->used_bytes) return false;
    uint64_t used = w->used_bytes - old_size + resume_bytes(&w->manifest);
    if (used > FOLIO_WEREAD_BOOK_BYTES) { errno = ENOSPC; return false; }
    // write_resume hashes the compact records. Only publication needs the
    // full manifest checksum, which includes all 4096 record slots.
    ++w->manifest.sequence;
    if (!write_resume(path, &w->manifest)) {
        int saved = errno;
        --w->manifest.sequence;
        (void)usage(w->manifest.book_id, &w->used_bytes);
        errno = saved;
        return false;
    }
    w->used_bytes = used; w->resume_slot = (int)slot; return true;
}
// Allocation failure must not be mistaken for a new book. Collection
// could otherwise discard the only recoverable checkpoint.
static bool load_resume(const char* id, int* slot, manifest_t** previous) {
    *slot = -1;
    manifest_t* best = NULL;
    for (unsigned i = 0; i < 2; ++i) {
        char path[PATH_CAP];
        if (!resume_path(path, id, i)) goto failed;
        manifest_t* next = allocate(sizeof(*next));
        if (!next) goto failed;
        if (load_index(path, id, 0, next) && (!best || next->sequence > best->sequence)) {
            manifest_free(best);
            best = next;
            *slot = (int)i;
        } else {
            bool no_memory = next->no_memory;
            manifest_free(next);
            if (no_memory) goto failed;
        }
    }
    if (!best) {
        best = allocate(sizeof(*best));
        if (!best) goto failed;
        if (!load_published(id, best, false)) {
            if (best->no_memory) goto failed;
            manifest_free(best); best = NULL;
        }
    }
    *previous = best;
    return true;
failed:
    manifest_free(best);
    return false;
}

static const char* skip_byline_space(const char* p) {
    for (;;) {
        if (*p == ' ' || *p == '\t') ++p;
        else if (!strncmp(p, "\xc2\xa0", 2)) p += 2;
        else if (!strncmp(p, "\xe3\x80\x80", 3)) p += 3;
        else return p;
    }
}

folio_weread_cache_writer_t* folio_weread_cache_begin(const char* id, const char* title, const char* author,
    const folio_weread_chapter_t* chapters, size_t count, char* error, size_t cap) {
    clear_error(error, cap);
    if (!id_valid(id) || !text_valid(title, 128, false) || !text_valid(author, 128, true) ||
        !chapters || !count || count > FOLIO_WEREAD_CHAPTER_LIMIT) {
        fail(error, cap, "微信读书目录或书籍标识无效。"); return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!memchr(chapters[i].uid, 0, 64) || !id_valid(chapters[i].uid) || !text_valid(chapters[i].title, 128, false)) {
            fail(error, cap, "章节标识或标题无效。"); return NULL;
        }
        for (size_t j = 0; j < i; ++j) if (!strcmp(chapters[i].uid, chapters[j].uid)) {
            fail(error, cap, "目录含有重复章节。"); return NULL;
        }
    }
    if (!folio_storage_lock(WAIT_MS)) { fail(error, cap, "TF 卡正忙。"); return NULL; }
    folio_weread_cache_writer_t* w = NULL; char dir[PATH_CAP];
    manifest_t* old = NULL;
    const char* reason = "已有下载任务，请稍后重试。";
    if (writer_active || cancelled()) goto failed;
    reason = "无法创建微信读书缓存目录，请检查 TF 卡。";
    if (!root_ready() || !book_dir(dir, id) || !directory(dir)) goto failed;
    reason = "内存不足，无法准备章节目录。";
    w = allocate(sizeof(*w));
    if (!w || !load_resume(id, &w->resume_slot, &old)) goto failed;
    w->manifest.records = allocate(count * sizeof(*w->manifest.records));
    if (!w->manifest.records) goto failed;
    w->manifest.magic = MANIFEST_MAGIC; w->manifest.version = FORMAT;
    w->manifest.count = (uint32_t)count; copy_text(w->manifest.book_id, 64, id);
    copy_text(w->manifest.title, 128, title);
    if (old) w->manifest.sequence = old->sequence;
    // A partial shelf response must not erase an already known byline.
    author = skip_byline_space(author);
    copy_text(w->manifest.author, sizeof(w->manifest.author), !*author && old ? old->author : author);
    for (size_t i = 0; i < count; ++i) {
        if (old) for (size_t j = 0; j < old->count; ++j)
            if (!strcmp(chapters[i].uid, old->records[j].chapter.uid) && old->records[j].key &&
                chapter_verify_images(old, &old->records[j], &w->check_images[i])) {
                w->manifest.records[i] = old->records[j];
                break;
            }
        copy_text(w->manifest.records[i].chapter.uid, 64, chapters[i].uid);
        copy_text(w->manifest.records[i].chapter.title, 128, chapters[i].title);
    }
    manifest_free(old); old = NULL;
    reason = "无法检查已有章节缓存，请检查 TF 卡。";
    if (cancelled() || !collect(&w->manifest) || !usage(id, &w->used_bytes)) goto failed;
    reason = "本书缓存空间不足。";
    if (w->used_bytes > FOLIO_WEREAD_BOOK_BYTES) goto failed;
    errno = 0;
    if (!checkpoint(w)) {
        if (errno != ENOSPC) reason = "无法保存下载进度，请检查 TF 卡。";
        goto failed;
    }
    writer_active = true; folio_storage_unlock(); return w;
failed:
    manifest_free(old);
    writer_free(w);
    folio_storage_unlock();
    fail(error, cap, cancelled() ? "缓存操作已取消。" : reason);
    return NULL;
}
bool folio_weread_cache_has_chapter(const folio_weread_cache_writer_t* w, size_t index) {
    if (!w || !folio_storage_lock(WAIT_MS)) return false;
    bool available = index < w->manifest.count && w->manifest.records[index].key != 0;
    folio_storage_unlock();
    return available;
}
folio_weread_cache_writer_t* folio_weread_cache_open_images(
    const char* id, size_t* count, char* error, size_t cap) {
    clear_error(error, cap);
    if (count) *count = 0;
    if (!folio_storage_lock(WAIT_MS)) { fail(error, cap, "TF 卡正忙。"); return NULL; }
    folio_weread_cache_writer_t* w = NULL;
    if (writer_active || !count || !id_valid(id) || !root_ready() || cancelled()) goto failed;
    w = allocate(sizeof(*w));
    if (!w || !load_published(id, &w->manifest, true)) goto failed;
    *count = w->manifest.count;
    w->images_only = true;
    writer_active = true;
    folio_storage_unlock();
    return w;
failed:
    writer_free(w);
    folio_storage_unlock();
    fail(error, cap, "无法核对已下载的章节，请继续下载或重新下载该章。");
    return NULL;
}
const char* folio_weread_cache_image_uid(const folio_weread_cache_writer_t* w, size_t index) {
    if (!w || !w->images_only || index >= w->manifest.count || !w->manifest.records[index].key) return NULL;
    return w->manifest.records[index].chapter.uid;
}
bool folio_weread_cache_write_chapter(folio_weread_cache_writer_t* w, size_t index,
    const uint8_t* raw, size_t size, folio_weread_content_kind_t kind, char* error, size_t cap) {
    clear_error(error, cap);
    if (!w || w->images_only || index >= w->manifest.count || !raw || !size || size > FOLIO_WEREAD_CHAPTER_BYTES ||
        (kind != FOLIO_WEREAD_TEXT && kind != FOLIO_WEREAD_XHTML)) return fail(error, cap, "章节内容或大小无效。");
    LOCK(); bool okay = false; char path[PATH_CAP], part[PATH_CAP];
    w->media_counted = false;
    sink_t sink = {.rich_text=true};
    if (!convert(raw, size, kind, &sink)) { fail(error, cap, "章节编码或 XHTML 不受支持，未保存。"); goto done; }
    chapter_record_t r = w->manifest.records[index];
    r.reserved = 0;
    r.source_size = (uint32_t)size; r.text_size = sink.output_size; r.kind = (uint32_t)kind;
    r.source_hash = hash(raw, size); r.text_hash = sink.output_hash;
    if (!r.source_hash || !r.text_hash) goto io; // Zero is reserved for an absent fingerprint.
    r.key = hash_bytes(hash(r.chapter.uid, strlen(r.chapter.uid)), &r.source_hash, sizeof(r.source_hash));
    r.key = hash_bytes(r.key, &r.kind, sizeof(r.kind));
    if(sink.has_markup)r.key=hash_bytes(r.key,&r.text_hash,sizeof(r.text_hash));
    if (!r.key) r.key = 1;
    uint64_t total = 0;
    for (size_t i = 0; i < w->manifest.count; ++i) {
        const chapter_record_t* c = i == index ? &r : &w->manifest.records[i];
        total += c->source_size + (uint64_t)c->text_size * 2;
    }
    /* collect() re-reads both published manifests to decide what
     * is unreferenced. Doing that for every chapter cost more than the chapter
     * itself; begin() and publish() still reclaim space. */
    if (total > FOLIO_WEREAD_BOOK_BYTES ||
        !object_path(path, w->manifest.book_id, 'c', r.key)) goto io;
    struct stat st;
    bool exists = cache_lstat(path, &st) == 0;
    if (!exists || !chapter_verify(&w->manifest, &r)) {
        uint64_t bytes = sizeof(chapter_header_t) + size + r.text_size;
        if (w->used_bytes + bytes > FOLIO_WEREAD_BOOK_BYTES) goto io;
        if (!named_path(part, w->manifest.book_id, "chapter.part") || !writable_path(part)) goto io;
        chapter_header_t h = {0}; h.magic = CHAPTER_MAGIC; h.version = CHAPTER_PLAIN; h.source_size = r.source_size;
        if(sink.has_markup)h.version=sink.extended_images ? CHAPTER_IMAGE_SOURCES : CHAPTER_RICH;
        h.text_size = r.text_size; h.source_hash = r.source_hash; h.text_hash = r.text_hash; h.kind = r.kind;
        h.checksum = hash(&h, offsetof(chapter_header_t, checksum));
        FILE* f = fopen(part, "wb"); if (!f) goto io;
        sink_t output = {.write = f,.rich_text=true};
        bool wrote = fwrite(&h, 1, sizeof(h), f) == sizeof(h) && memory_transfer(f, (uint8_t*)raw, size, true) &&
                     convert(raw, size, kind, &output) && output.output_size == h.text_size && output.output_hash == h.text_hash;
        if (!close_write(f, wrote) || cancelled() ||
            (exists && (!folio_storage_validate_parent(path, NULL, 0) || unlink(path))) || rename(part, path)) {
            unlink(part); goto io;
        }
    }
    if (!exists) w->used_bytes += sizeof(chapter_header_t) + (uint64_t)size + r.text_size;
    chapter_record_t previous = w->manifest.records[index]; w->manifest.records[index] = r;
    if (!checkpoint(w)) { w->manifest.records[index] = previous; goto io; }
    okay = true; goto done;
io:
    fail(error, cap, cancelled() ? "缓存操作已取消。" : "章节未提交：TF 卡写入失败、内容损坏或超过每书 64 MiB 缓存上限。");
done:
    folio_storage_unlock(); return okay;
}

static bool published_matches(const manifest_t* current, uint32_t body_size) {
    manifest_t* published = allocate(sizeof(*published));
    if (!published) return false;
    // Compare before the expensive body verification. Journal sequence and
    // derived body/checksum fields are not part of the requested content.
    bool same = !cancelled() && load_published(current->book_id, published, false) &&
        published->magic == current->magic && published->version == current->version &&
        published->count == current->count && published->reserved == current->reserved &&
        published->body_size == body_size &&
        !memcmp(published->book_id, current->book_id, sizeof(current->book_id)) &&
        !memcmp(published->title, current->title, sizeof(current->title)) &&
        !memcmp(published->author, current->author, sizeof(current->author)) &&
        !memcmp(published->records, current->records, record_bytes(current));
    char body_path[PATH_CAP];
    if (same) same = object_path(body_path, published->book_id, 'b', published->body_hash) &&
        file_hash(body_path, published->body_size, published->body_hash);
    // Never trust begin()'s earlier checks: a damaged raw/text object must not
    // become acceptable merely because the derived published body is intact.
    for (size_t i = 0; same && i < current->count; ++i)
        if (current->records[i].key)
            same = !cancelled() && chapter_verify(current, &current->records[i]);
    manifest_free(published);
    return same && !cancelled();
}

bool folio_weread_cache_publish(folio_weread_cache_writer_t* w, char* out, size_t out_cap, char* error, size_t cap) {
    if (out && out_cap) *out = 0;
    clear_error(error, cap);
    char destination[PATH_CAP];
    if (!w || w->images_only || !out || !book_path(destination, w->manifest.book_id) || strlen(destination) >= out_cap)
        return fail(error, cap, "缓存发布参数无效。");
    LOCK(); bool okay = false; char part[PATH_CAP], final[PATH_CAP]; FILE* body = NULL;
    char hidden[PATH_CAP];struct stat hidden_info;
    if(named_path(hidden,w->manifest.book_id,"entry.wrb") && cache_lstat(hidden,&hidden_info)==0)copy_text(destination,sizeof(destination),hidden);
    uint64_t bytes = 0;
    for (size_t i = 0; i < w->manifest.count; ++i) if (w->manifest.records[i].key && w->manifest.records[i].text_size)
        bytes += w->manifest.records[i].text_size + 1u;
    if (!bytes || bytes > FOLIO_WEREAD_BOOK_BYTES || cancelled()) goto done;
    if (published_matches(&w->manifest, (uint32_t)bytes)) {
        book_path(out, w->manifest.book_id); okay = true; goto done;
    }
    // Missing, changed or damaged publications use the existing repair path.
    if (cancelled() || !collect(&w->manifest) ||
        !quota(w->manifest.book_id, bytes + SNAPSHOT_BYTES)) goto done;
    if (!named_path(part, w->manifest.book_id, "body.part") || !writable_path(part)) goto done;
    body = fopen(part, "wb"); if (!body) goto done;
    bool wrote = true;
    for (size_t i = 0; wrote && i < w->manifest.count; ++i) {
        const chapter_record_t* r = &w->manifest.records[i]; if (!r->key || !r->text_size) continue;
        FILE* f; chapter_header_t h; uint64_t a, b;
        if (!chapter_open(&w->manifest, r, &f, &h)) { wrote = false; break; }
        wrote = stream_hash(f, h.source_size, &a, NULL) && a == h.source_hash &&
                stream_hash(f, h.text_size, &b, body) && b == h.text_hash && fputc('\n', body) != EOF;
        if (fclose(f)) wrote = false;
    }
    if (!close_write(body, wrote)) { body = NULL; unlink(part); goto done; }
    body = NULL; FILE* f = fopen(part, "rb"); uint64_t body_hash = 0;
    if (!f) goto done;
    bool read = stream_hash(f, (uint32_t)bytes, &body_hash, NULL); if (fclose(f)) read = false;
    if (!read || !object_path(final, w->manifest.book_id, 'b', body_hash)) goto done;
    struct stat st;
    if (cache_lstat(final, &st) == 0) {
        if (file_hash(final, (uint32_t)bytes, body_hash)) unlink(part);
        else if (!folio_storage_validate_parent(final, NULL, 0) || unlink(final) || rename(part, final)) goto done;
    }
    else if (rename(part, final)) goto done;
    // Borrow the writer's immutable records while holding the storage lock.
    manifest_t snapshot = w->manifest;
    manifest_t* published = &snapshot;
    published->body_size = (uint32_t)bytes;
    published->body_hash = body_hash;
    // Resume sequence is journal bookkeeping, not content identity. Repeating
    // an unchanged download must preserve the published revision and progress.
    published->sequence = 1;
    published->checksum = snapshot_checksum(published);
    bool prepared = object_path(final, published->book_id, 'm', published->checksum);
    bool existing_manifest = prepared && cache_lstat(final, &st) == 0;
    bool manifest_matches = false;
    if (existing_manifest) {
        manifest_t check = {0};
        manifest_matches = load_index(final, published->book_id, published->checksum, &check);
        free(check.records);
        if (check.no_memory) goto done;
    }
    if (prepared && !manifest_matches) {
        prepared = named_path(part, published->book_id, "manifest.part") && writable_path(part);
        f = prepared ? fopen(part, "wb") : NULL;
        prepared = f && close_write(f, write_snapshot(f, published));
        if (prepared) prepared = !cancelled() &&
            (!existing_manifest || (folio_storage_validate_parent(final, NULL, 0) && unlink(final) == 0)) && rename(part, final) == 0;
    }
    if (!prepared) goto done;
    pointer_t p[2]; pointers(published->book_id, p);
    unsigned active = p[1].sequence > p[0].sequence ? 1 : 0;
    if (p[active].sequence && p[active].manifest_hash == published->checksum) {
        book_path(out,w->manifest.book_id); okay = true; goto done;
    }
    unsigned target = p[0].sequence > p[1].sequence ? 1 : 0;
    uint32_t seq = p[0].sequence > p[1].sequence ? p[0].sequence : p[1].sequence;
    if (seq == UINT32_MAX || !writable_path(destination) || cancelled()) goto done;
    if (cache_lstat(destination, &st) == 0 && (!S_ISREG(st.st_mode) || st.st_size > (off_t)(2 * sizeof(pointer_t)))) {
        goto done;
    }
    pointer_t pointer = {0}; pointer.magic = POINTER_MAGIC; pointer.version = FORMAT; pointer.sequence = seq + 1;
    copy_text(pointer.book_id, sizeof(pointer.book_id), published->book_id); pointer.manifest_hash = published->checksum;
    pointer.checksum = hash(&pointer, offsetof(pointer_t, checksum));
    f = fopen(destination, "r+b"); if (!f && errno == ENOENT) f = fopen(destination, "w+b");
    okay = f && close_write(f, fseek(f, (long)(target * sizeof(pointer_t)), SEEK_SET) == 0 &&
                           fwrite(&pointer, 1, sizeof(pointer), f) == sizeof(pointer));
    if (okay) book_path(out,w->manifest.book_id);
done:
    if (body) fclose(body);
    if (!okay) fail(error, cap, cancelled() ? "缓存发布已取消。" : "无法发布缓存：无可读章节、文件损坏、空间不足或 TF 卡写入失败。");
    folio_storage_unlock(); return okay;
}
void folio_weread_cache_close(folio_weread_cache_writer_t* w) {
    if (!w) return;
    if (folio_storage_lock(UINT32_MAX)) { writer_active = false; writer_free(w); folio_storage_unlock(); }
}
bool folio_weread_cache_book_id(const char* path,char* out,size_t cap) {
    if(out&&cap)*out=0;
    return folio_wr_path_id(path,out,cap);
}
bool folio_weread_cache_path(const char* id, char* path, size_t cap) {
    if (path && cap) *path = 0;
    char full[PATH_CAP];
    if (!path || !book_path(full, id) || strlen(full) >= cap) return false;
    copy_text(path, cap, full); return true;
}
static manifest_t* open_manifest(const char* path, char* error, size_t cap, bool full) {
    char id[64];
    if (!folio_weread_cache_book_id(path, id, sizeof(id))) { fail(error, cap, "微信读书缓存路径无效。"); return NULL; }
    manifest_t* m = allocate(sizeof(*m));
    if (!m) { fail(error, cap, "内存不足，无法读取微信读书缓存。"); return NULL; }
    if (!load_published(id, m, full)) { manifest_free(m); fail(error, cap, "微信读书缓存不完整或已损坏，请重新缓存。"); return NULL; }
    return m;
}
bool folio_weread_cache_prepare(const char* path, folio_epub_t* result, char* error, size_t cap) {
    clear_error(error, cap); if (result) memset(result, 0, sizeof(*result));
    if (!result) return fail(error, cap, "阅读缓存参数无效。");
    LOCK(); manifest_t* m = open_manifest(path, error, cap, true); bool okay = false;
    if (!m) goto done;
    for (size_t i = 0; i < m->count; ++i) if (m->records[i].key && m->records[i].text_size) ++result->chapter_count;
    if (!result->chapter_count) goto done;
    result->chapters = allocate(result->chapter_count * sizeof(*result->chapters));
    if (!result->chapters) { fail(error, cap, "内存不足，无法读取目录。"); goto done; }
    uint32_t offset = 0; size_t at = 0;
    for (size_t i = 0; i < m->count; ++i) {
        const chapter_record_t* r = &m->records[i]; if (!r->key || !r->text_size) continue;
        if (r->kind == FOLIO_WEREAD_XHTML) result->chapters[at].wr_source = r->key;
        result->chapters[at].offset = offset; copy_text(result->chapters[at].title, 128, r->chapter.title);
        offset += r->text_size + 1; ++at;
    }
    okay = offset == m->body_size && object_path(result->text_path, m->book_id, 'b', m->body_hash);
    if (okay) {
        copy_text(result->title, sizeof(result->title), m->title);
        // The export stamp stores manifest, file size and media fingerprint.
        // Only layout depends on the last field, never saved text positions.
        char path_stamp[PATH_CAP];
        uint64_t stamp[3];
        if (named_path(path_stamp, m->book_id, "export.stamp") && read_exact(path_stamp, stamp, sizeof(stamp)))
            result->source_hash = stamp[2];
    }
done:
    manifest_free(m);
    if (!okay) { free(result->chapters); memset(result, 0, sizeof(*result)); if (error && cap && !*error) fail(error, cap, "缓存正文与目录不一致。"); }
    folio_storage_unlock(); return okay;
}
/* The immutable object key comes from the verified manifest. Never trust a
 * size stored on removable media until the header and file bounds agree. */
static uint8_t* note_source(const char* path, uint64_t source, chapter_header_t* h) {
    char id[64], name[PATH_CAP];
    struct stat st;
    if (!source || !folio_weread_cache_book_id(path, id, sizeof(id)) || !object_path(name, id, 'c', source) ||
        !folio_storage_validate_parent(name, NULL, 0) || cache_lstat(name, &st) || !ordinary_file(&st)) return NULL;
    FILE* f = fopen(name, "rb");
    if (!f) return NULL;
    bool okay = fread(h, sizeof(*h), 1, f) == 1 && h->magic == CHAPTER_MAGIC &&
        h->version >= CHAPTER_PLAIN && h->version <= CHAPTER_IMAGE_SOURCES && h->kind == FOLIO_WEREAD_XHTML &&
        h->checksum == hash(h, offsetof(chapter_header_t, checksum)) &&
        h->source_size && h->source_size <= FOLIO_WEREAD_CHAPTER_BYTES && h->text_size <= FOLIO_WEREAD_CHAPTER_BYTES &&
        (uint64_t)st.st_size == sizeof(*h) + h->source_size + h->text_size;
    uint8_t* raw = okay ? allocate(h->source_size + 1) : NULL;
    okay = raw && memory_transfer(f, raw, h->source_size, false) && hash(raw, h->source_size) == h->source_hash;
    fclose(f);
    if (!okay) { free(raw); return NULL; }
    return raw;
}
size_t folio_weread_notes(const char* path, const folio_epub_chapter_t* chapter, folio_note_span_t** refs) {
    *refs = NULL;
    if (!chapter->wr_source || !folio_storage_lock(WAIT_MS)) return 0;
    chapter_header_t h;
    uint8_t* raw = note_source(path, chapter->wr_source, &h);
    folio_storage_unlock();
    size_t count = 0;
    bool numbered = raw && (strstr((char*)raw, "注") || strstr((char*)raw, "\u8a3b")) &&
        (strchr((char*)raw, '[') || strstr((char*)raw, "\uff3b") || strstr((char*)raw, "&#"));
    if (raw && (numbered || strstr((char*)raw, "foot") || strstr((char*)raw, "href"))) {
        wr_note_scan_t* scan = allocate(sizeof(*scan));
        numbered_notes_t* numbers = numbered ? allocate(sizeof(*numbers)) : NULL;
        sink_t sink = chapter_sink(&h);
        sink.notes = scan;
        sink.numbered = numbers;
        bool okay = scan && convert(raw, h.source_size, h.kind, &sink) &&
            sink.output_size == h.text_size && sink.output_hash == h.text_hash;
        for (size_t i = 0; okay && i < scan->count; ++i) if (scan->fragments[i]) {
            scan->depth = 0; scan->targets = true;
            sink = chapter_sink(&h); sink.notes = scan;
            okay = convert(raw, h.source_size, h.kind, &sink);
            break;
        }
        if (okay && numbers) merge_numbered_notes(scan, numbers, h.source_size);
        free(numbers);
        if (okay && scan->count) {
            *refs = allocate(scan->count * sizeof(**refs));
            for (size_t i = 0; *refs && i < scan->count; ++i) {
                folio_note_span_t ref = scan->refs[i];
                if (!ref.key || ref.end < ref.start) continue;
                ref.start += chapter->offset; ref.end += chapter->offset;
                (*refs)[count++] = ref;
            }
        }
        free(scan);
    }
    free(raw);
    return count;
}
bool folio_weread_note_text(const char* path, uint64_t source, uint64_t key, char* out, size_t cap) {
    if (!out || !cap || !folio_storage_lock(WAIT_MS)) return false;
    out[0] = 0;
    chapter_header_t h;
    uint8_t* raw = note_source(path, source, &h);
    folio_storage_unlock();
    size_t start = (size_t)(key >> 32), len = (uint32_t)key;
    sink_t sink = {.text = out, .text_cap = cap, .rich_text = true,
                   .legacy_images = raw && h.version < CHAPTER_IMAGE_SOURCES};
    bool okay = raw && start < h.source_size && len <= h.source_size - start &&
        convert(raw + start, len, FOLIO_WEREAD_XHTML, &sink) && sink.text_used;
    free(raw);
    if (!okay) out[0] = 0;
    return okay;
}
bool folio_weread_cache_metadata(const char* path, char* title, size_t title_cap, char* author, size_t author_cap,
    char* error, size_t cap) {
    clear_error(error, cap); if (title && title_cap) *title = 0; if (author && author_cap) *author = 0;
    LOCK(); manifest_t* m = open_manifest(path, error, cap, false);
    if (m) { copy_text(title, title_cap, m->title); copy_text(author, author_cap, skip_byline_space(m->author)); }
    bool okay = m != NULL; manifest_free(m); folio_storage_unlock(); return okay;
}
uint64_t folio_weread_cache_revision(const char* path) {
    if (!folio_storage_lock(WAIT_MS)) return 0;
    manifest_t* m = open_manifest(path, NULL, 0, true); uint64_t result = m ? m->checksum : 0;
    manifest_free(m); folio_storage_unlock(); return result;
}
size_t folio_weread_cache_chapter_count(const char* path) {
    if (!folio_storage_lock(WAIT_MS)) return 0;
    manifest_t* m = open_manifest(path, NULL, 0, false); size_t count = 0;
    if (m) for (size_t i = 0; i < m->count; ++i)
        if (m->records[i].key) ++count;
    manifest_free(m); folio_storage_unlock(); return count;
}
uint32_t folio_weread_cache_complete_size(const char* path, const char* const* uids, size_t count) {
    if (!uids || !count || count > FOLIO_WEREAD_CHAPTER_LIMIT || !folio_storage_lock(WAIT_MS)) return 0;
    manifest_t* m = open_manifest(path, NULL, 0, false);
    bool complete = m && m->count == count;
    for (size_t i = 0; complete && i < count; ++i)
        complete = m->records[i].key && uids[i] && !strcmp(m->records[i].chapter.uid, uids[i]);
    uint32_t size = complete ? m->body_size : 0;
    manifest_free(m); folio_storage_unlock(); return size;
}
bool folio_weread_cache_chapter_available(const char* path, const char* uid) {
    if (!id_valid(uid) || !folio_storage_lock(WAIT_MS)) return false;
    manifest_t* m = open_manifest(path, NULL, 0, false); bool found = false;
    if (m) for (size_t i = 0; i < m->count; ++i) if (!strcmp(uid, m->records[i].chapter.uid)) {
        found = m->records[i].key && chapter_verify(m, &m->records[i]); break;
    }
    manifest_free(m); folio_storage_unlock(); return found;
}
bool folio_weread_cache_presence(const char* path, const char* const* uids, size_t count, bool* present) {
    if (!uids || !present || count > FOLIO_WEREAD_CHAPTER_LIMIT) return false;
    memset(present, 0, count * sizeof(*present));
    if (!folio_storage_lock(WAIT_MS)) return false;
    manifest_t* m = open_manifest(path, NULL, 0, false);
    if (m) for (size_t i = 0; i < count; ++i) {
        if (!uids[i] || !id_valid(uids[i])) continue;
        for (size_t j = 0; j < m->count; ++j) if (!strcmp(uids[i], m->records[j].chapter.uid)) {
            present[i] = m->records[j].key != 0;
            break;
        }
    }
    bool okay = m != NULL;
    manifest_free(m); folio_storage_unlock(); return okay;
}
bool folio_weread_cache_images(folio_weread_cache_writer_t* w,size_t index,folio_wr_image_visitor_t visit,void* ctx) {
    if(!w || index>=w->manifest.count || !folio_storage_lock(WAIT_MS))return false;
    const chapter_record_t* r=&w->manifest.records[index];
    if(!w->images_only && (r->reserved & FOLIO_WEREAD_RECORD_IMAGES) && !w->check_images[index]){
        folio_storage_unlock();return true;
    }
    bool okay=true;
    if(r->kind==FOLIO_WEREAD_XHTML){
        chapter_header_t h;FILE* f=NULL;uint8_t* raw=NULL;
        okay=chapter_open(&w->manifest,r,&f,&h);
        if(okay){raw=allocate(h.source_size);okay=raw && memory_transfer(f,raw,h.source_size,false) && hash(raw,h.source_size)==h.source_hash;}
        if(f && fclose(f))okay=false;
        sink_t sink={.rich_text=true,.visit_image=visit,.image_context=ctx};
        if (okay && w->images_only) sink.legacy_images = h.version < CHAPTER_IMAGE_SOURCES;
        if(okay)okay=convert(raw,h.source_size,h.kind,&sink);
        if (okay && w->images_only && sink.has_markup)
            okay = sink.output_size == h.text_size && sink.output_hash == h.text_hash;
        if(okay && !w->images_only && sink.has_markup && h.version < CHAPTER_IMAGE_SOURCES &&
           (sink.output_size != h.text_size || sink.output_hash != h.text_hash))
            okay=folio_weread_cache_write_chapter(w,index,raw,h.source_size,FOLIO_WEREAD_XHTML,NULL,0);
        free(raw);
    }
    folio_storage_unlock();return okay;
}
bool folio_weread_cache_mark_images(folio_weread_cache_writer_t* w,size_t index) {
    if(!w || index>=w->manifest.count || !folio_storage_lock(WAIT_MS))return false;
    /* The bit rides along with the next chapter checkpoint and with publish.
     * Writing a checkpoint here would duplicate one per chapter for no gain:
     * a lost bit only costs one extra image scan after a crash. */
    w->manifest.records[index].reserved |= FOLIO_WEREAD_RECORD_IMAGES;
    w->check_images[index] = false;
    folio_storage_unlock();return true;
}
typedef enum { IMAGE_IO_ERROR, IMAGE_BROKEN, IMAGE_PNG, IMAGE_JPEG } image_type_t;
static uint32_t wr_crc(uint32_t crc, const uint8_t* p, size_t n);

/* Match the decoder's framing checks without reading a full image during pagination.
 * An I/O error must never authorize replacing a possibly intact file. */
static image_type_t image_type(const char* file, const struct stat* st) {
    uint8_t head[33], tail[12];
    if (!ordinary_file(st) || st->st_size < 0 || st->st_size > 2 * 1024 * 1024) return IMAGE_IO_ERROR;
    if ((size_t)st->st_size < sizeof(head) + sizeof(tail)) return IMAGE_BROKEN;
    int fd = open(file, O_RDONLY);
    if (fd < 0) return IMAGE_IO_ERROR;
    off_t offset = st->st_size - (off_t)sizeof(tail);
    bool okay = read_all(fd, head, sizeof(head)) && lseek(fd, offset, SEEK_SET) == offset &&
                read_all(fd, tail, sizeof(tail));
    if (close(fd) || !okay) return IMAGE_IO_ERROR;
    if (!memcmp(head, "\xff\xd8\xff", 3) && tail[10] == 0xff && tail[11] == 0xd9) return IMAGE_JPEG;
    if (!memcmp(head, "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16) &&
        !memcmp(tail, "\0\0\0\0IEND\xae\x42\x60\x82", 12)) {
        uint32_t crc = wr_crc(0, head + 12, 17);
        if (head[29] == (crc >> 24) && head[30] == (uint8_t)(crc >> 16) &&
            head[31] == (uint8_t)(crc >> 8) && head[32] == (uint8_t)crc) return IMAGE_PNG;
    }
    return IMAGE_BROKEN;
}

static uint32_t png_u32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
// An intact IHDR/IEND pair does not rule out lost data between them. Check
// chunk CRCs on explicit repair and install only, never during pagination.
static image_type_t verified_image_type(const char* file, const struct stat* st) {
    image_type_t type = image_type(file, st);
    if (type != IMAGE_PNG) return type;
    int fd = open(file, O_RDONLY);
    if (fd < 0) return IMAGE_IO_ERROR;
    uint8_t header[8], data[1024];
    size_t left = (size_t)st->st_size - 8;
    bool pixels = false;
    if (lseek(fd, 8, SEEK_SET) != 8) type = IMAGE_IO_ERROR;
    while (type == IMAGE_PNG && left) {
        if (left < 12) { type = IMAGE_BROKEN; break; }
        if (cancelled() || !read_all(fd, header, 8)) { type = IMAGE_IO_ERROR; break; }
        uint32_t size = png_u32(header);
        if (size > left - 12) { type = IMAGE_BROKEN; break; }
        if (!memcmp(header + 4, "IDAT", 4) && size) pixels = true;
        uint32_t crc = wr_crc(0, header + 4, 4);
        left -= size + 12;
        while (size) {
            size_t n = size > sizeof(data) ? sizeof(data) : size;
            if (cancelled() || !read_all(fd, data, n)) { type = IMAGE_IO_ERROR; break; }
            crc = wr_crc(crc, data, n);
            size -= n;
            cooperate();
        }
        if (type != IMAGE_PNG || !read_all(fd, data, 4)) { type = IMAGE_IO_ERROR; break; }
        if (png_u32(data) != crc) type = IMAGE_BROKEN;
    }
    if (close(fd) || type == IMAGE_IO_ERROR) return IMAGE_IO_ERROR;
    return pixels ? type : IMAGE_BROKEN;
}

static bool image_path(const char* id, const char* key, image_type_t type, char* file, size_t cap) {
    char dir[PATH_CAP];
    if (!key || strlen(key) != 16 || strspn(key, "0123456789abcdef") != 16 || !book_dir(dir, id)) return false;
    int n = snprintf(file, cap, "%s/img-%s.%s", dir, key, type == IMAGE_PNG ? "png" : "jpg");
    return n > 0 && (size_t)n < cap && folio_storage_validate_parent(file, NULL, 0);
}

bool folio_weread_image_file(const char* path, const char* key, char* file, size_t cap) {
    char id[FOLIO_WEREAD_ID_CAP];
    if (!file || !cap || !folio_wr_path_id(path, id, sizeof(id))) return false;
    const image_type_t types[] = {IMAGE_PNG, IMAGE_JPEG};
    for (size_t i = 0; i < 2; ++i) {
        struct stat st;
        if (image_path(id, key, types[i], file, cap) && !cache_lstat(file, &st) &&
            image_type(file, &st) == types[i]) return true;
    }
    return false;
}

bool folio_weread_cache_image_ready(const folio_weread_cache_writer_t* w, const char* key) {
    char file[PATH_CAP];
    if (!w) return false;
    const image_type_t types[] = {IMAGE_PNG, IMAGE_JPEG};
    for (size_t i = 0; i < 2; ++i) {
        struct stat st;
        if (!image_path(w->manifest.book_id, key, types[i], file, sizeof(file)) || cache_lstat(file, &st)) continue;
        if (image_type(file, &st) != types[i]) continue;
        return !w->images_only || types[i] != IMAGE_PNG || verified_image_type(file, &st) == IMAGE_PNG;
    }
    return false;
}

bool folio_weread_install_image(folio_weread_cache_writer_t* w, const char* key) {
    char tmp[PATH_CAP], file[PATH_CAP];
    struct stat st;
    if (!w || !named_path(tmp, w->manifest.book_id, FOLIO_WEREAD_IMAGE_PART) ||
        !folio_storage_validate_parent(tmp, NULL, 0) || cache_lstat(tmp, &st)) return false;
    image_type_t type = verified_image_type(tmp, &st);
    if ((type != IMAGE_PNG && type != IMAGE_JPEG) ||
        !image_path(w->manifest.book_id, key, type, file, sizeof(file)) || cancelled()) return false;
    // FatFs cannot rename over an existing file. Remove only confirmed damage
    // after the replacement is complete, never a valid sibling or a link.
    if (!cache_lstat(file, &st)) {
        if (verified_image_type(file, &st) != IMAGE_BROKEN || cancelled() || unlink(file)) return false;
        w->media_counted = false;
    } else if (errno != ENOENT) return false;
    if (rename(tmp, file)) return false;
    // A partial repair keeps the previous EPUB. Drop only its pagination
    // checkpoints, never the two progress/bookmark slots or the export stamp.
    if (!w->layout_invalidated && book_path(tmp, w->manifest.book_id)) {
        int n = snprintf(file, sizeof(file), FOLIO_SD_ROOT "/.folio/progress/%016llx.l",
                         (unsigned long long)folio_wr_path_hash(tmp));
        if (n > 0 && n < (int)sizeof(file) && writable_path(file))
            (void)unlink(file);
        w->layout_invalidated = true;
    }
    return true;
}
static bool map_chapter(const manifest_t* m, const chapter_record_t* r, uint32_t target, bool reverse, uint32_t* result) {
    chapter_header_t h; FILE* f; if (!chapter_open(m, r, &f, &h)) return false;
    uint8_t* raw = allocate(h.source_size);uint8_t* compare=allocate(4096);
    bool okay = raw != NULL && compare != NULL;
    if (okay) okay = memory_transfer(f, raw, h.source_size, false) && hash(raw, h.source_size) == h.source_hash;
    sink_t sink = chapter_sink(&h);
    sink.compare = f; sink.compare_buffer = compare; sink.compare_left = h.text_size;
    sink.target = target; sink.map = true; sink.reverse = reverse;
    /* Source offset zero denotes chapter start, including leading markup or BOM. */
    sink.found = reverse && target == 0;
    if (okay) okay = convert(raw, h.source_size, h.kind, &sink) && sink.found &&
                     sink.output_size == h.text_size && sink.output_hash == h.text_hash &&
                     !sink.compare_left && sink.compare_at==sink.compare_used;
    if (fclose(f)) okay = false;
    free(compare);free(raw); if (okay) *result = sink.result; return okay;
}
bool folio_weread_cache_local_to_cloud(const char* path, uint32_t offset, folio_weread_position_t* position,
    char* error, size_t cap) {
    clear_error(error, cap); if (position) memset(position, 0, sizeof(*position));
    if (!position) return fail(error, cap, "位置参数无效。");
    LOCK(); manifest_t* m = open_manifest(path, error, cap, true); bool okay = false;
    if (m) {
        uint32_t start = 0;
        for (size_t i = 0; i < m->count; ++i) {
            const chapter_record_t* r = &m->records[i]; if (!r->key || !r->text_size) continue;
            if (offset >= start && offset <= start + r->text_size) {
                okay = map_chapter(m, r, offset - start, false, &position->offset_utf16);
                if (okay) { copy_text(position->book_id, 64, m->book_id); copy_text(position->chapter_uid, 64, r->chapter.uid);
                    position->source_size = r->source_size; position->source_hash = r->source_hash; position->kind = (folio_weread_content_kind_t)r->kind;
                    position->text_offset = offset - start; position->text_size = r->text_size; }
                break;
            }
            start += r->text_size + 1;
        }
    }
    manifest_free(m); if (!okay && error && cap && !*error) fail(error, cap, "当前位置无法精确对应云端，未上传。");
    folio_storage_unlock(); return okay;
}
bool folio_weread_cache_cloud_to_local(const char* path, const folio_weread_position_t* position,
    uint32_t* offset, char* error, size_t cap) {
    clear_error(error, cap); if (offset) *offset = 0;
    if (!position || !offset || !memchr(position->book_id, 0, 64) || !id_valid(position->book_id) ||
        !memchr(position->chapter_uid, 0, 64) || !id_valid(position->chapter_uid)) return fail(error, cap, "云端位置参数无效。");
    LOCK(); manifest_t* m = open_manifest(path, error, cap, true); bool okay = false;
    if (m && !strcmp(position->book_id, m->book_id)) {
        uint32_t start = 0;
        for (size_t i = 0; i < m->count; ++i) {
            const chapter_record_t* r = &m->records[i]; if (!r->key || !r->text_size) continue;
            if (!strcmp(position->chapter_uid, r->chapter.uid)) {
                bool same = !position->source_hash || (position->source_hash == r->source_hash &&
                    position->source_size == r->source_size && (uint32_t)position->kind == r->kind);
                uint32_t local;
                okay = same && map_chapter(m, r, position->offset_utf16, true, &local);
                if (okay) *offset = start + local;
                break;
            }
            start += r->text_size + 1;
        }
    }
    manifest_free(m); if (!okay && error && cap && !*error) fail(error, cap, "云端位置未缓存、正文已改变或不能精确映射。");
    folio_storage_unlock(); return okay;
}
bool folio_weread_cache_matches_raw(const folio_weread_position_t* position, const uint8_t* raw, size_t size,
    folio_weread_content_kind_t kind) {
    return position && raw && size && size <= FOLIO_WEREAD_CHAPTER_BYTES && size == position->source_size &&
           kind == position->kind && position->source_hash && hash(raw, size) == position->source_hash;
}

#include "folio_weread_export.inc"

#include "../net/folio_wr_notes_map.inc"
