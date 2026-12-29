#include "folio_mobi.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

// Each PalmDOC record is compressed independently. Keep just one record
// and the markup state in RAM, even when a tag or code point spans records.
#define MOBI_TEXT_LIMIT (128u * 1024u * 1024u)
#define MOBI_IMAGE_LIMIT (2u * 1024u * 1024u)
#define MOBI_RECORD_LIMIT 65536u
#define MOBI_TOC_LIMIT 4096u
#define MOBI_HUFF 17480u
#define MOBI_DICT_LIMIT (2u * 1024u * 1024u)
#define MOBI_DICT_BLOCKS 64u
#define MOBI_HUFF_DEPTH 12u

extern bool folio_io_cancelled(void) __attribute__((weak));
static bool stopped(void) {
    return folio_io_cancelled && folio_io_cancelled();
}
static void* alloc_bytes(size_t bytes) {
#ifdef ESP_PLATFORM
    void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return malloc(bytes);
}
static bool fail(char* error, size_t cap, const char* reason) {
    if (error && cap) snprintf(error, cap, "%s", reason);
    return false;
}
static uint16_t u16(const uint8_t* p) {
    return ((uint16_t)p[0] << 8) | p[1];
}
static uint32_t u32(const uint8_t* p) {
    return ((uint32_t)u16(p) << 16) | u16(p + 2);
}
typedef struct {
    FILE* file;
    uint32_t size, length, encoding, first_image, cover, huff_start, huff_count;
    uint16_t count, text_count, compression, extra;
    char title[128], author[128];
} mobi_t;

static bool read_at(const mobi_t* b, uint32_t at, void* dst, size_t size) {
    return at <= b->size && size <= b->size - at && !fseek(b->file, (long)at, SEEK_SET) &&
           fread(dst, 1, size, b->file) == size;
}
static bool record(const mobi_t* b, unsigned i, uint32_t* at, uint32_t* length) {
    uint8_t row[12];
    bool last = i + 1u == b->count;
    if (i >= b->count || !read_at(b, 78u + i * 8u, row, last ? 4 : 12)) return false;
    *at = u32(row);
    uint32_t end = last ? b->size : u32(row + 8);
    if (*at < 78u + 8u * b->count || *at >= end || end > b->size) return false;
    *length = end - *at;
    return true;
}

static unsigned utf8(uint32_t cp, char out[4]) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    unsigned n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (unsigned i = n - 1; i; --i) { out[i] = (char)(0x80 | (cp & 63)); cp >>= 6; }
    out[0] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | cp);
    return n;
}
static uint32_t western(uint8_t c) {
    static const uint16_t high[32] = {
        0x20ac,0xfffd,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
        0x02c6,0x2030,0x0160,0x2039,0x0152,0xfffd,0x017d,0xfffd,
        0xfffd,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
        0x02dc,0x2122,0x0161,0x203a,0x0153,0xfffd,0x017e,0x0178
    };
    return c >= 128 && c <= 159 ? high[c - 128] : c;
}

static void label(const mobi_t* b, uint32_t offset, uint32_t length, char* out, size_t cap) {
    uint8_t data[256];
    if (length > sizeof(data)) length = sizeof(data);
    if (!read_at(b, offset, data, length)) return;
    size_t n = 0;
    for (size_t i = 0; i < length && data[i];) {
        char buf[4];
        unsigned len = 1;
        uint8_t c = data[i];
        if (c <= ' ') {
            if (n && out[n-1] != ' ' && n + 1 < cap) out[n++] = ' ';
            ++i;
            continue;
        }
        if (b->encoding == 1252) {
            len = utf8(western(c), buf);
            ++i;
        } else {
            if (c >= 0x80) {
                if (c < 0xc2 || c > 0xf4) break;
                len = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
                if (len > length - i) break;
                for (unsigned j = 1; j < len; ++j) if ((data[i+j] & 0xc0) != 0x80) return;
            }
            memcpy(buf, data + i, len);
            i += len;
        }
        if (n + len >= cap) break;
        memcpy(out + n, buf, len); n += len;
    }
    if (n && out[n-1] == ' ') --n;
    out[n] = 0;
}

static void metadata(mobi_t* b, uint32_t at, uint32_t size, const uint8_t* h, uint32_t header) {
    uint32_t start = u32(h+84), length = u32(h+88);
    if (start >= header && start < size && length <= size-start)
        label(b, at + start, length, b->title, sizeof(b->title));
    if (header < 132 || !(u32(h+128) & 0x40) || size - header < 12) return;
    uint8_t field[12];
    if (!read_at(b, at + header, field, 12) || memcmp(field, "EXTH", 4)) return;
    uint32_t end = u32(field+4), count = u32(field+8);
    if (end < 12 || end > size - header || count > 4096) return;
    uint32_t base = at + header, pos = 12;
    for (uint32_t i = 0; i < count; ++i) {
        if (end - pos < 8 || !read_at(b, base+pos, field, 8) || stopped()) return;
        uint32_t tag = u32(field), n = u32(field+4);
        if (n < 8 || n > end-pos) return;
        uint32_t value = base + pos + 8;
        if (tag == 100 && !b->author[0]) label(b, value, n-8, b->author, sizeof(b->author));
        if (tag == 503 && n > 8) label(b, value, n-8, b->title, sizeof(b->title));
        if (tag == 201 && n == 12 && read_at(b, value, field, 4)) b->cover = u32(field);
        pos += n;
    }
}

static bool open_book(const char* path, mobi_t* b, char* error, size_t cap) {
    *b = (mobi_t){.cover = UINT32_MAX, .first_image = UINT32_MAX};
    uint8_t pdb[78], h[244] = {0};
    b->file = fopen(path, "rb");
    if (!b->file || fseek(b->file, 0, SEEK_END)) goto invalid;
    long size = ftell(b->file);
    if (size < 94 || size > INT32_MAX) goto invalid;
    b->size = (uint32_t)size;
    if (!read_at(b, 0, pdb, sizeof(pdb)) || memcmp(pdb + 60, "BOOKMOBI", 8)) goto invalid;
    b->count = u16(pdb+76);
    uint32_t at, len;
    if (!record(b, 0, &at, &len) || len < 92 ||
        !read_at(b, at, h, len < sizeof(h) ? len : sizeof(h)) ||
        memcmp(h + 16, "MOBI", 4) || u32(h+20) < 76 || u32(h+20) > len-16) goto invalid;
    uint32_t header = u32(h+20) + 16;
    b->compression = u16(h);
    b->length = u32(h+4);
    b->text_count = u16(h+8);
    b->encoding = u32(h+28);
    if (u16(h+12)) return fail(error, cap, "不支持加密的 MOBI，请使用未加密的书籍。");
    if (u32(h+36) >= 8) return fail(error, cap, "暂不支持纯 KF8 格式，请转换为 EPUB。");
    if (b->compression != 1 && b->compression != 2 && b->compression != MOBI_HUFF)
        return fail(error, cap, "暂不支持该 MOBI 压缩方式。");
    if (b->encoding != 1252 && b->encoding != 65001)
        return fail(error, cap, "暂不支持该 MOBI 编码。");
    if (!b->text_count || b->text_count >= b->count || !b->length || b->length > MOBI_TEXT_LIMIT) goto invalid;
    if (header >= 112) b->first_image = u32(h+108);
    if (header >= 120) { b->huff_start = u32(h+112); b->huff_count = u32(h+116); }
    if (header >= 244 && u32(h+36) >= 5) b->extra = u16(h+242);
    metadata(b, at, len, h, header);
    return true;
invalid:
    return fail(error, cap, "MOBI 文件不完整或格式无效。");
}

static void copy_label(char* dst, size_t cap, const char* text) {
    if (!dst || !cap) return;
    size_t n = strlen(text);
    if (n >= cap) n = cap - 1;
    while (n && ((unsigned char)text[n] & 0xc0) == 0x80) --n;
    memcpy(dst, text, n);
    dst[n] = 0;
}

bool folio_mobi_metadata(const char* path, char* title, size_t tc, char* author, size_t ac) {
    mobi_t b;
    bool okay = open_book(path, &b, NULL, 0);
    copy_label(title, tc, b.title);
    copy_label(author, ac, b.author);
    if (b.file) fclose(b.file);
    return okay;
}

typedef struct {
    FILE* file;
    uint32_t start, length, left;
} mobi_picture_t;

static bool mobi_picture_read(void* context, uint8_t* dst, size_t length) {
    mobi_picture_t* p = context;
    if (length > p->left || stopped() || fread(dst, 1, length, p->file) != length) return false;
    p->left -= (uint32_t)length;
    return true;
}

static bool mobi_picture_rewind(void* context) {
    mobi_picture_t* p = context;
    p->left = p->length;
    return !stopped() && !fseek(p->file, (long)p->start, SEEK_SET);
}

static void mobi_picture_close(void* context) {
    mobi_picture_t* p = context;
    fclose(p->file);
    free(p);
}

static bool open_picture(const char* path, const char* key, folio_image_source_t* source, bool allow_stream) {
    if (!source) return false;
    *source = (folio_image_source_t){0};
    mobi_t b;
    if (!open_book(path, &b, NULL, 0)) goto done;
    uint32_t index = b.cover;
    if (key) {
        if (strlen(key) != 16 || strspn(key, "0123456789abcdef") != 16) goto done;
        uint64_t n = strtoull(key, NULL, 16);
        if (!n || n > b.count) goto done;
        index = (uint32_t)n - 1;
    }
    uint32_t at, len;
    if (b.first_image <= b.text_count || b.first_image >= b.count || index >= b.count - b.first_image ||
        !record(&b, b.first_image + index, &at, &len) || len > FOLIO_ILLUSTRATION_LIMIT || len < 8) goto done;
    if (len <= MOBI_IMAGE_LIMIT) {
        uint8_t* image = alloc_bytes(len);
        if (image) {
            if (!read_at(&b, at, image, len) || stopped() ||
                (memcmp(image, "\x89PNG\r\n\x1a\n", 8) && memcmp(image, "\xff\xd8\xff", 3))) free(image);
            else { source->bytes = image; source->size = len; }
            goto done;
        }
    }
    if (allow_stream && key && !stopped() && !fseek(b.file, (long)at, SEEK_SET)) {
        mobi_picture_t* p = alloc_bytes(sizeof(*p));
        if (!p) goto done;
        *p = (mobi_picture_t){.file = b.file, .start = at, .length = len, .left = len};
        b.file = NULL;
        *source = (folio_image_source_t){.size = len, .context = p, .read = mobi_picture_read,
                                        .rewind = mobi_picture_rewind, .close = mobi_picture_close};
    }
done:
    if (b.file) fclose(b.file);
    return source->size != 0;
}

bool folio_mobi_image_source(const char* path, const char* key, folio_image_source_t* source) {
    return open_picture(path, key, source, true);
}

uint8_t* folio_mobi_image(const char* path, const char* key, size_t* size) {
    if (!size) return NULL;
    folio_image_source_t source;
    bool okay = open_picture(path, key, &source, false);
    *size = okay ? source.size : 0;
    return okay ? source.bytes : NULL;
}

static bool trim_extras(const uint8_t* p, size_t* n, uint16_t flags) {
    for (unsigned mask = 0x8000; mask > 1; mask >>= 1) {
        if (!(flags & mask)) continue;
        uint32_t skip = 0;
        unsigned i = 0;
        for (;;) {
            if (i >= *n || i >= 4) return false;
            uint8_t c = p[*n - 1 - i];
            skip |= (uint32_t)(c & 127) << (7 * i++);
            if (c & 128) break;
        }
        if (skip < i || skip > *n) return false;
        *n -= skip;
    }
    if (flags & 1) {
        if (!*n) return false;
        size_t skip = (p[*n - 1] & 3) + 1;
        if (skip > *n) return false;
        *n -= skip;
    }
    return true;
}

static bool palmdoc(const uint8_t* data, size_t len, uint8_t* out, size_t* used) {
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        uint8_t c = data[i++];
        if (c >= 1 && c <= 8) {
            if (c > len-i || c > MOBI_RECORD_LIMIT-n) return false;
            memcpy(out+n, data+i, c);
            n += c; i += c;
        } else if (c < 128) {
            if (n == MOBI_RECORD_LIMIT) return false;
            out[n++] = c;
        } else if (c < 192) {
            if (i == len) return false;
            unsigned pair = ((unsigned)(c & 63) << 8) | data[i++];
            size_t distance = pair >> 3, size = (pair & 7) + 3;
            if (!distance || distance > n || size > MOBI_RECORD_LIMIT-n) return false;
            while (size--) { out[n] = out[n-distance]; ++n; }
        } else {
            if (MOBI_RECORD_LIMIT-n < 2) return false;
            out[n++] = ' '; out[n++] = c ^ 128;
        }
    }
    *used = n;
    return true;
}

typedef struct {
    uint8_t* blocks[MOBI_DICT_BLOCKS];
    uint32_t lengths[MOBI_DICT_BLOCKS], count, bits;
    uint32_t lookup[256], minimum[33], maximum[33];
} huff_t;

static bool huff_tables(const mobi_t* b, huff_t* h, uint8_t* scratch) {
    uint32_t at, n;
    if (b->huff_start <= b->text_count || b->huff_start >= b->count ||
        b->huff_count < 2 || b->huff_count-1 > MOBI_DICT_BLOCKS || b->huff_count > b->count - b->huff_start ||
        !record(b, b->huff_start, &at, &n) || n < 1024 || n > MOBI_RECORD_LIMIT ||
        !read_at(b, at, scratch, n) || memcmp(scratch, "HUFF", 4)) return false;
    uint32_t first = u32(scratch+8), second = u32(scratch+12);
    if (first > n-1024 || second > n-256) return false;
    for (unsigned i = 0; i < 256; ++i) h->lookup[i] = u32(scratch+first+4*i);
    for (unsigned i = 1; i <= 32; ++i) {
        h->minimum[i] = u32(scratch+second+8*(i-1));
        h->maximum[i] = u32(scratch+second+8*(i-1)+4);
    }
    size_t total = 0;
    for (unsigned i = 0; i < b->huff_count-1; ++i) {
        if (stopped() || !record(b, b->huff_start+i+1, &at, &n) ||
            n < 18 || n > MOBI_DICT_LIMIT-total) return false;
        total += n;
        uint8_t* p = h->blocks[i] = alloc_bytes(n);
        if (!p || !read_at(b, at, p, n) || memcmp(p, "CDIC", 4) || u32(p+4) != 16) return false;
        if (!i) {
            h->count = u32(p+8); h->bits = u32(p+12);
            if (!h->count || h->bits > 15 || ((h->count-1) >> h->bits) != b->huff_count-2) return false;
        }
        unsigned phrases = h->count - (i << h->bits);
        if (phrases > (1u << h->bits)) phrases = 1u << h->bits;
        if (u32(p+8) != h->count || u32(p+12) != h->bits || phrases > (n-16)/2) return false;
        h->lengths[i] = n-16;
    }
    return true;
}

// Decode nested dictionary phrases on a bounded work stack, not the task stack.
static bool huff_decode(const huff_t* h, const uint8_t* data, size_t len, uint8_t* out, size_t* used) {
    typedef struct { const uint8_t* bytes; size_t size, bit; } cursor_t;
    cursor_t stack[MOBI_HUFF_DEPTH] = {{data, len, 0}};
    size_t depth = 1, n = 0, budget = MOBI_RECORD_LIMIT * 3u;
    while (depth) {
        cursor_t* c = &stack[depth-1];
        size_t left = c->size * 8 - c->bit;
        if (!left) { --depth; continue; }
        if (!budget--) return false;
        size_t pos = c->bit >> 3;
        uint64_t window = 0;
        for (unsigned i = 0; i < 5; ++i)
            window = (window << 8) | (pos+i < c->size ? c->bytes[pos+i] : 0);
        uint32_t code = (uint32_t)(window >> (8 - (c->bit & 7)));
        uint32_t item = h->lookup[code >> 24], bits = item & 31, max = item >> 8;
        if (!bits) return false;
        if (!(item & 128)) {
            while (bits <= 32 && (code >> (32-bits)) < h->minimum[bits]) ++bits;
            if (bits > 32) return false;
            max = h->maximum[bits];
        }
        if (bits > left) { --depth; continue; }
        c->bit += bits;
        uint32_t value = code >> (32-bits);
        if (value > max || max-value >= h->count) return false;
        uint32_t number = max-value, block = number >> h->bits;
        const uint8_t* table = h->blocks[block]+16;
        uint32_t offset = u16(table + 2*(number & ((1u << h->bits)-1)));
        uint32_t slots = h->count - (block << h->bits);
        if (slots > (1u << h->bits)) slots = 1u << h->bits;
        if (offset < slots * 2 || offset > h->lengths[block]-2) return false;
        uint16_t entry = u16(table + offset);
        size_t count = entry & 0x7fff;
        if (count > h->lengths[block]-offset-2) return false;
        const uint8_t* phrase = table + offset + 2;
        if (entry & 0x8000) {
            if (count > MOBI_RECORD_LIMIT-n) return false;
            memcpy(out+n, phrase, count); n += count;
        } else {
            if (depth == MOBI_HUFF_DEPTH) return false;
            stack[depth++] = (cursor_t){phrase, count, 0};
        }
    }
    *used = n;
    return true;
}

typedef struct {
    const mobi_t* book;
    folio_epub_t* result;
    FILE* file;
    uint32_t written, line, scalar, minimum;
    unsigned need, quote;
    size_t tag_size, entity_size, title_size, capacity, buffered;
    bool in_tag, in_entity, space, heading, after_break, centered, linked, markup, clipped;
    bool comment, chapter_suffix;
    unsigned dashes;
    char skip[12], tag[1024], entity[24], title[128], buffer[4096];
} text_t;

static bool flush_text(text_t* s) {
    if (s->buffered && fwrite(s->buffer, 1, s->buffered, s->file) != s->buffered) return false;
    s->buffered = 0;
    return true;
}
static bool output(text_t* s, const char* bytes, size_t n) {
    if (n > MOBI_TEXT_LIMIT-s->written || n > sizeof(s->buffer)) return false;
    if (n > sizeof(s->buffer)-s->buffered && !flush_text(s)) return false;
    memcpy(s->buffer + s->buffered, bytes, n);
    s->buffered += n;
    s->written += n;
    return true;
}
static bool finish_line(text_t* s) {
    s->space = false;
    if (s->line == s->written) return true;
    s->title[s->title_size] = 0;
    folio_epub_t* r = s->result;
    bool numbered = !strncasecmp(s->title, "chapter ", 8) ||
        (s->chapter_suffix && !strncmp(s->title, "第", 3));
    // MOBI page breaks can split any paragraph. Do not add those fragments
    // or the hyperlinks in the book's printed TOC as duplicate chapters.
    bool inferred = !s->linked && !s->clipped && (numbered || (s->after_break && s->centered));
    if (s->title_size && (s->heading || inferred) &&
        r->chapter_count < MOBI_TOC_LIMIT) {
        if (r->chapter_count == s->capacity) {
            size_t capacity = s->capacity ? 2*s->capacity : 16;
            folio_epub_chapter_t* entries = alloc_bytes(capacity * sizeof(*entries));
            if (!entries) return false;
            if (r->chapter_count) memcpy(entries, r->chapters, r->chapter_count * sizeof(*entries));
            free(r->chapters);
            r->chapters = entries;
            s->capacity = capacity;
        }
        folio_epub_chapter_t* entry = &r->chapters[r->chapter_count++];
        memset(entry, 0, sizeof(*entry));
        memcpy(entry->title, s->title, s->title_size);
        entry->offset = s->line;
    }
    s->title_size = 0;
    s->clipped = s->after_break = s->linked = s->centered = s->chapter_suffix = false;
    if (!output(s, "\n", 1)) return false;
    s->line = s->written;
    return true;
}
static bool character(text_t* s, uint32_t cp) {
    if (cp == '\n' || cp == '\r' || cp == ' ' || cp == '\t' || cp == 0xa0) {
        if (!s->markup && (cp == '\n' || cp == '\r')) return finish_line(s);
        s->space = s->line < s->written;
        return true;
    }
    if (cp < 32 || cp == 0xfeff || cp == 0xad || cp == 0x200b || cp == 127) return true;
    // Recognize chapter, volume, episode and both forms of section near the ordinal.
    if (s->title_size > 3 && s->title_size <= 42 &&
        (cp == 0x7ae0 || cp == 0x5377 || cp == 0x56de || cp == 0x8282 || cp == 0x7bc0))
        s->chapter_suffix = true;
    char bytes[5];
    unsigned n = 0;
    if (s->space) bytes[n++] = ' ';
    s->space = false;
    n += utf8(cp, bytes + n);
    if (s->title_size + n >= sizeof(s->title)) s->clipped = true;
    if (!s->clipped) { memcpy(s->title+s->title_size, bytes, n); s->title_size += n; }
    return output(s, bytes, n);
}

static bool entity(text_t* s, bool complete) {
    static const struct { const char* name; uint32_t cp; } named[] = {
        {"amp",38}, {"lt",60}, {"gt",62}, {"quot",34}, {"apos",39}, {"nbsp",160},
        {"mdash",0x2014}, {"ndash",0x2013}, {"hellip",0x2026}, {"ldquo",0x201c},
        {"rdquo",0x201d}, {"lsquo",0x2018}, {"rsquo",0x2019}, {"copy",0xa9},
        {"emsp",0x3000}, {"ensp",32}, {"middot",0xb7}, {"shy",0xad}
    };
    s->in_entity = false;
    s->entity[s->entity_size] = 0;
    if (complete && s->entity[0] == '#') {
        bool hex = s->entity[1] == 'x' || s->entity[1] == 'X';
        char* first = s->entity + (hex ? 2 : 1);
        char* end;
        unsigned long cp = strtoul(first, &end, hex ? 16 : 10);
        if (end > first && !*end && cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff))
            return character(s, cp);
    }
    if (complete) for (size_t i = 0; i < sizeof(named)/sizeof(*named); ++i)
        if (!strcmp(s->entity, named[i].name)) return character(s, named[i].cp);
    if (!character(s, '&')) return false;
    for (size_t i = 0; i < s->entity_size; ++i)
        if (!character(s, (unsigned char)s->entity[i])) return false;
    return !complete || character(s, ';');
}
static bool picture(text_t* s, const char* attributes) {
    const char* p = strstr(attributes, "recindex");
    if (!p || (p != attributes && !isspace((unsigned char)p[-1]))) return true;
    p += 8;
    while (isspace((unsigned char)*p)) ++p;
    if (*p != '=') return true;
    ++p;
    while (isspace((unsigned char)*p)) ++p;
    if (*p == '"' || *p == '\'') ++p;
    unsigned long index = strtoul(p, NULL, 10);
    const mobi_t* b = s->book;
    if (!index || b->first_image <= b->text_count || b->first_image >= b->count ||
        index > b->count-b->first_image) return true;
    char marker[18];
    snprintf(marker, sizeof(marker), "\x1e%016lx", index);
    return finish_line(s) && output(s, marker, 17) && finish_line(s);
}

static bool tag(text_t* s) {
    s->tag[s->tag_size] = 0;
    char* name = s->tag;
    bool close = *name == '/';
    if (close) ++name;
    char* end = name + strcspn(name, " \t\r\n/");
    char* attributes = *end ? end+1 : end;
    *end = 0;
    if (s->skip[0]) {
        if (close && !strcmp(name, s->skip)) *s->skip = 0;
        return true;
    }
    if (!close && (!strcmp(name, "head") || !strcmp(name, "script") || !strcmp(name, "style"))) {
        strcpy(s->skip, name);
        return true;
    }
    if (!close && !strcmp(name, "img")) return picture(s, attributes);
    if (!close && !strcmp(name, "a") && (strstr(attributes, "filepos") || strstr(attributes, "href")))
        s->linked = true;
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2]) {
        if (!finish_line(s)) return false;
        s->heading = !close;
    } else if (!strcmp(name, "mbp:pagebreak") || !strcmp(name, "pagebreak")) {
        if (!finish_line(s)) return false;
        s->after_break = true;
    } else if (!strcmp(name, "p") || !strcmp(name, "div") || !strcmp(name, "br") ||
               !strcmp(name, "hr") || !strcmp(name, "li") || !strcmp(name, "tr") ||
               !strcmp(name, "blockquote") || !strcmp(name, "center") || !strcmp(name, "body")) {
        if (!finish_line(s)) return false;
        s->centered = !close && (!strcmp(name, "center") || strstr(attributes, "center"));
    } else if (!strcmp(name, "td")) {
        s->space = s->line < s->written;
    }
    return true;
}
static bool consume(text_t* s, uint32_t cp) {
    if (s->comment) {
        if (cp == '>' && s->dashes >= 2) s->comment = false;
        s->dashes = cp == '-' ? s->dashes + 1 : 0;
        return true;
    }
    if (s->in_tag) {
        if (s->quote) {
            if (cp == s->quote) s->quote = 0;
        } else if (cp == '"' || cp == '\'') s->quote = cp;
        else if (cp == '>') {
            s->in_tag = false;
            return tag(s);
        }
        if (s->tag_size + 1 < sizeof(s->tag))
            s->tag[s->tag_size++] = cp < 128 ? (char)tolower((int)cp) : '?';
        if (s->tag_size == 3 && !memcmp(s->tag, "!--", 3)) {
            s->in_tag = false;
            s->comment = true;
            s->dashes = 0;
        }
        return true;
    }
    if (s->in_entity) {
        if (cp == ';') return entity(s, true);
        if (s->entity_size + 1 < sizeof(s->entity) && cp < 128 && (isalnum((int)cp) || cp == '#')) {
            s->entity[s->entity_size++] = (char)cp;
            return true;
        }
        if (!entity(s, false)) return false;
    }
    if (cp == '<') {
        s->in_tag = s->markup = true;
        s->tag_size = 0;
        return true;
    }
    if (s->skip[0]) return true;
    if (cp == '&') { s->in_entity = true; s->entity_size = 0; return true; }
    return character(s, cp);
}
static bool text_block(text_t* s, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = data[i];
        if (s->book->encoding == 1252) {
            if (!consume(s, western(c))) return false;
        } else if (s->need) {
            if ((c & 0xc0) != 0x80) return false;
            s->scalar = (s->scalar << 6) | (c & 63);
            if (!--s->need && (s->scalar < s->minimum || s->scalar > 0x10ffff ||
                (s->scalar >= 0xd800 && s->scalar <= 0xdfff) || !consume(s, s->scalar))) return false;
        } else if (c < 128) {
            if (!consume(s, c)) return false;
        } else {
            if (c < 0xc2 || c > 0xf4) return false;
            s->need = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            s->minimum = s->need == 1 ? 0x80 : s->need == 2 ? 0x800 : 0x10000;
            s->scalar = c & (0x3f >> s->need);
        }
    }
    return true;
}

static bool extract(const mobi_t* b, FILE* output_file, folio_epub_t* result, char* error, size_t cap) {
    uint8_t* packed = alloc_bytes(MOBI_RECORD_LIMIT);
    uint8_t* decoded = alloc_bytes(MOBI_RECORD_LIMIT);
    text_t* s = calloc(1, sizeof(*s));
    huff_t* h = NULL;
    bool okay = false;
    const char* reason = "内存不足，无法读取 MOBI。";
    if (!packed || !decoded || !s) goto done;
    s->file = output_file;
    s->result = result;
    s->book = b;
    if (b->compression == MOBI_HUFF) {
        h = calloc(1, sizeof(*h));
        if (!h) goto done;
        reason = "无法读取 MOBI 压缩字典。";
        if (!huff_tables(b, h, packed)) goto done;
    }
    reason = "MOBI 正文损坏或不完整。";
    uint32_t left = b->length;
    for (unsigned i = 1; i <= b->text_count; ++i) {
        uint32_t at, length;
        if (stopped() || !record(b, i, &at, &length) || length > MOBI_RECORD_LIMIT ||
            !read_at(b, at, packed, length)) goto done;
        size_t n = length, used = 0;
        if (!trim_extras(packed, &n, b->extra)) goto done;
        const uint8_t* bytes = decoded;
        if (b->compression == 1) { bytes = packed; used = n; }
        else if (b->compression == 2) {
            if (!palmdoc(packed, n, decoded, &used)) goto done;
        } else if (!huff_decode(h, packed, n, decoded, &used)) goto done;
        if (used > left) {
            if (i != b->text_count || used-left > 3) goto done;
            used = left;
        }
        if (!text_block(s, bytes, used)) goto done;
        left -= used;
#ifdef ESP_PLATFORM
        if (!(i % 32)) vTaskDelay(1);
#endif
    }
    if (left || s->need || stopped() || (s->in_entity && !entity(s, false)) || !finish_line(s)) goto done;
    reason = "MOBI 没有可阅读的正文。";
    if (!s->written) goto done;
    reason = "无法写入 MOBI 文本缓存，请检查 TF 卡。";
    okay = flush_text(s);
done:
    if (h) for (unsigned i = 0; i < MOBI_DICT_BLOCKS; ++i) free(h->blocks[i]);
    free(h); free(packed); free(decoded); free(s);
    return okay || fail(error, cap, stopped() ? "打开书籍已取消。" : reason);
}

typedef struct {
    uint64_t source;
    uint32_t length, count;
} index_t;

static uint64_t index_hash(const index_t* h, const folio_epub_chapter_t* entries) {
    const uint8_t* p = (const uint8_t*)entries;
    uint64_t value = h->source ^ h->length;
    for (size_t i = 0; i < h->count * sizeof(*entries); ++i)
        value = (value ^ p[i]) * UINT64_C(1099511628211);
    return value;
}

static bool load_toc(const char* path, folio_epub_t* r) {
    struct stat st;
    if (stat(r->text_path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > MOBI_TEXT_LIMIT)
        return false;
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    index_t h;
    uint64_t digest;
    folio_epub_chapter_t* entries = NULL;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.source == r->source_hash &&
              h.length == (uint32_t)st.st_size && h.count <= MOBI_TOC_LIMIT;
    if (ok && h.count) {
        entries = alloc_bytes(h.count * sizeof(*entries));
        ok = entries && fread(entries, sizeof(*entries), h.count, f) == h.count;
    }
    ok = ok && fread(&digest, sizeof(digest), 1, f) == 1 && digest == index_hash(&h, entries) &&
         fgetc(f) == EOF && !ferror(f);
    if (fclose(f)) ok = false;
    if (!ok) { free(entries); return false; }
    r->chapters = entries;
    r->chapter_count = h.count;
    return true;
}

// The text file is committed before its optional, checksummed table of contents.
// A missing or torn index simply causes extraction on the next open.
bool folio_mobi_prepare(const char* path, folio_epub_t* r, char* error, size_t cap) {
    mobi_t book;
    bool ok = open_book(path, &book, error, cap);
    if (!ok) { if (book.file) fclose(book.file); return false; }
    memcpy(r->title, book.title, sizeof(r->title));
    char toc[sizeof(r->text_path)+8], tmp[sizeof(r->text_path)+8];
    snprintf(toc, sizeof(toc), "%s.toc", r->text_path);
    if (!stopped() && load_toc(toc, r)) { fclose(book.file); return true; }
    snprintf(tmp, sizeof(tmp), "%s.XXXXXX", r->text_path);
    int fd = mkstemp(tmp);
    FILE* output_file = fd >= 0 ? fdopen(fd, "wb") : NULL;
    if (!output_file) {
        if (fd >= 0) { close(fd); unlink(tmp); }
        fclose(book.file);
        return fail(error, cap, "无法创建 MOBI 文本缓存，请检查 TF 卡。");
    }
    ok = extract(&book, output_file, r, error, cap);
    fclose(book.file);
    long length = ftell(output_file);
    if (fclose(output_file) || length <= 0) ok = false;
    if (ok && !stopped()) {
        // FatFs cannot rename over an existing file.
        if (unlink(r->text_path) && errno != ENOENT) ok = false;
        if (ok && rename(tmp, r->text_path)) ok = false;
    } else ok = false;
    if (!ok) {
        unlink(tmp);
        free(r->chapters); r->chapters = NULL; r->chapter_count = 0;
        if (!error || !cap || !*error) fail(error, cap, "无法保存 MOBI 文本缓存，请检查 TF 卡。");
        return false;
    }
    index_t header = { r->source_hash, (uint32_t)length, (uint32_t)r->chapter_count };
    uint64_t digest = index_hash(&header, r->chapters);
    FILE* index = fopen(toc, "wb");
    if (index) {
        bool saved = fwrite(&header, sizeof(header), 1, index) == 1 &&
            (!header.count || fwrite(r->chapters, sizeof(*r->chapters), header.count, index) == header.count) &&
            fwrite(&digest, sizeof(digest), 1, index) == 1;
        if (fclose(index) || !saved) unlink(toc);
    }
    return true;
}
