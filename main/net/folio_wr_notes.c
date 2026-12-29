#define _POSIX_C_SOURCE 200809L
#include "folio_wr_notes.h"
#include "folio_wr_notes_map.h"
#include "../book/folio_weread_paths.h"
#include "folio_storage.h"
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

// Rows have individual checksums so pagination need not read the whole book.
// Always verify the full owner even though names use a shorter prefix.
typedef struct {
    char magic[8], book_id[64];
    uint8_t owner[32];
    uint64_t generation, last_key;
    uint32_t count, size;
    uint64_t checksum;
} header_t;

typedef struct {
    folio_wr_note_t value;
    uint64_t checksum;
} record_t;
_Static_assert(sizeof(header_t) == 136, "Note header layout");
_Static_assert(sizeof(record_t) == 1920, "Note record layout");

typedef struct {
    header_t current, next;
    char names[3][FOLIO_STORAGE_PATH_CAP];
    const char* path;
    FILE* in;
    FILE* out;
    void* map;
    uint64_t revision, room;
    record_t buffer;
    folio_wr_note_t change;
} store_t;

static uint64_t mix(uint64_t seed, const void* bytes, size_t n) {
    const uint8_t* p = bytes;
    while (n--) {
        seed ^= *p++;
        seed *= UINT64_C(1099511628211);
    }
    return seed;
}

static uint64_t checksum(const void* p, size_t n) {
    return mix(UINT64_C(14695981039346656037), p, n);
}

static uint64_t fingerprint(const folio_wr_note_t* row) {
    uint64_t h = checksum(&row->kind, 1);
    if (row->kind == FOLIO_WR_THOUGHT) h = mix(h, &row->is_private, 1);
    const char* parts[] = {row->id, row->book_id, row->chapter_uid, row->range, row->quote, row->content};
    for (size_t i = 0; i < sizeof(parts) / sizeof(*parts); ++i)
        h = mix(h, parts[i], strlen(parts[i]) + 1);
    return h;
}

static bool valid_owner(const uint8_t owner[32]) {
    static const uint8_t zero[32];
    return owner && memcmp(owner, zero, 32);
}

static bool valid_kind(uint8_t kind) {
    return kind == FOLIO_WR_HIGHLIGHT || kind == FOLIO_WR_THOUGHT;
}

static bool identifier(const char* id, size_t capacity) {
    size_t n = strnlen(id, capacity);
    if (!n || n == capacity) return false;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)id[i] <= 32 || (unsigned char)id[i] > 126) return false;
    return true;
}

static bool valid_fields(const folio_wr_note_t* row, const header_t* h) {
    return valid_kind(row->kind) && row->is_private <= 1 &&
        memchr(row->book_id, 0, sizeof(row->book_id)) && !strcmp(row->book_id, h->book_id) &&
        (!row->chapter_uid[0] || identifier(row->chapter_uid, sizeof(row->chapter_uid))) &&
        (!row->range[0] || identifier(row->range, sizeof(row->range))) &&
        folio_wr_valid_text(row->quote, sizeof(row->quote)) &&
        folio_wr_valid_text(row->content, sizeof(row->content));
}

static bool slot(store_t* s, int index) {
    FILE* file = fopen(s->names[index], "rb");
    if (!file) return errno == ENOENT;
    header_t h;
    bool ok = fread(&h, sizeof(h), 1, file) == 1 && !memcmp(h.magic, "FOLION01", 8) &&
        h.generation && (h.generation & 1) == (uint64_t)index &&
        h.count <= FOLIO_WR_NOTES_MAX && h.size == sizeof(record_t) &&
        h.checksum == checksum(&h, offsetof(header_t, checksum)) &&
        !memcmp(h.owner, s->current.owner, 32) &&
        !memcmp(h.book_id, s->current.book_id, sizeof(h.book_id)) &&
        !fseek(file, 0, SEEK_END) && ftell(file) == (long)(sizeof(h) + h.count * sizeof(record_t));
    if (fclose(file) || !ok) return false;
    if (h.generation > s->current.generation) s->current = h;
    return true;
}

static void close_store(store_t* s) {
    if (!s) return;
    if (s->in) fclose(s->in);
    if (s->out) {
        fclose(s->out);
        unlink(s->names[2]);
    }
    folio_wr_map_close(s->map);
    free(s);
    folio_storage_unlock();
}

static store_t* open_store(const char* path, const uint8_t owner[32], bool write) {
    if (!path || !valid_owner(owner) || !folio_storage_lock(3000)) return NULL;
    store_t* s = calloc(1, sizeof(*s));
    if (!s) {
        folio_storage_unlock();
        return NULL;
    }
    s->path = path;
    header_t* h = &s->current;
    memcpy(h->magic, "FOLION01", 8);
    memcpy(h->owner, owner, 32);
    h->size = sizeof(record_t);
    char safe[FOLIO_STORAGE_PATH_CAP], name[48] = "notes-";
    if (!folio_storage_normalize(path, safe, sizeof(safe), NULL, 0) || strcmp(safe, path) ||
        !folio_storage_validate_parent(path, NULL, 0) ||
        !folio_wr_path_id(path, h->book_id, sizeof(h->book_id))) goto fail;
    for (size_t i = 0; i < 16; ++i) snprintf(name + 6 + 2*i, 3, "%02x", (unsigned)owner[i]);
    for (int i = 0; i < 3; ++i) {
        snprintf(name + 38, 4, ".%c", "abt"[i]);
        if (!folio_wr_aux(path, name, s->names[i], sizeof(s->names[i])) ||
            !folio_storage_validate_parent(s->names[i], NULL, 0)) goto fail;
    }
    if (!slot(s, 0) || !slot(s, 1)) goto fail;
    if (h->count) {
        s->in = fopen(s->names[h->generation & 1], "rb");
        if (!s->in || fseek(s->in, sizeof(header_t), SEEK_SET)) goto fail;
    }
    if (write) {
        if (h->generation == UINT64_MAX || (unlink(s->names[2]) && errno != ENOENT)) goto fail;
        // Include both retained snapshots and the staging file in the cache quota.
        s->room = folio_wr_notes_room(h->book_id);
        if (s->room < sizeof(header_t)) goto fail;
        s->room -= sizeof(header_t);
        int fd = open(s->names[2], O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) goto fail;
        s->out = fdopen(fd, "wb");
        if (!s->out) {
            close(fd);
            unlink(s->names[2]);
            goto fail;
        }
        s->next = *h;
        s->next.generation++;
        s->next.count = 0;
        if (fwrite(&s->next, sizeof(s->next), 1, s->out) != 1) goto fail;
    }
    return s;
fail:
    close_store(s);
    return NULL;
}

static uint64_t record_checksum(const record_t* record, uint64_t generation, size_t index) {
    uint64_t h = checksum(&generation, sizeof(generation));
    return mix(h ^ index, record, offsetof(record_t, checksum));
}

static bool read_row(store_t* s, size_t index) {
    if (!(index % 16) && !folio_wr_notes_continue()) return false;
    record_t* disk = &s->buffer;
    const folio_wr_note_t* row = &disk->value;
    return fread(disk, sizeof(*disk), 1, s->in) == 1 &&
        disk->checksum == record_checksum(disk, s->current.generation, index) &&
        row->key && row->key <= s->current.last_key && row->version &&
        row->version <= s->current.generation && row->mapped <= 1 &&
        row->state <= FOLIO_WR_CONFLICT && row->op <= FOLIO_WR_DELETE &&
        (row->state == FOLIO_WR_SYNCED) == (row->op == FOLIO_WR_NONE) &&
        // FOLION01 originally kept all creates id-less. A receipt now uses
        // the same id field but can never coexist with a sendable create.
        (!row->id[0] ? row->op == FOLIO_WR_CREATE :
            (row->op != FOLIO_WR_CREATE || row->state >= FOLIO_WR_UNCERTAIN) &&
            identifier(row->id, sizeof(row->id))) &&
        !memcmp(row->owner, s->current.owner, 32) && valid_fields(row, &s->current);
}

static bool write_row(store_t* s, const folio_wr_note_t* row) {
    if (s->next.count >= FOLIO_WR_NOTES_MAX || s->room < sizeof(record_t) ||
        (!(s->next.count % 16) && !folio_wr_notes_continue())) return false;
    s->room -= sizeof(record_t);
    if (row != &s->buffer.value) s->buffer.value = *row;
    s->buffer.checksum = record_checksum(&s->buffer, s->next.generation, s->next.count++);
    return fwrite(&s->buffer, sizeof(s->buffer), 1, s->out) == 1;
}

static bool commit(store_t* s) {
    header_t* h = &s->next;
    h->checksum = checksum(h, offsetof(header_t, checksum));
    bool ok = folio_wr_notes_continue() && !fseek(s->out, 0, SEEK_SET) && fwrite(h, sizeof(*h), 1, s->out) == 1 &&
        !fflush(s->out) && !fsync(fileno(s->out));
    if (fclose(s->out)) ok = false;
    s->out = NULL;
    // FatFS cannot rename over an existing target. Keep the active slot.
    const char* target = s->names[h->generation & 1];
    if (!ok || (unlink(target) && errno != ENOENT) || rename(s->names[2], target)) {
        unlink(s->names[2]);
        return false;
    }
    return true;
}

static bool verified(store_t* s) {
    if (!s->map) s->map = folio_wr_map_open(s->path, &s->revision);
    return s->map && s->revision;
}

static bool lookup(const char* path, const uint8_t owner[32], size_t offset, uint64_t key,
                   folio_wr_note_t* out, size_t cap, size_t* total) {
    if (!total) return false;
    *total = 0;
    if (cap > FOLIO_WR_NOTES_MAX || (cap && !out)) return false;
    if (cap) memset(out, 0, cap * sizeof(*out));
    store_t* s = open_store(path, owner, false);
    if (!s) return false;
    bool ok = true;
    if (key) {
        // Rows are appended with increasing keys. Merges preserve order.
        size_t lo = 0, hi = s->current.count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            ok = !fseek(s->in, sizeof(header_t) + mid * sizeof(record_t), SEEK_SET) && read_row(s, mid);
            if (!ok) break;
            folio_wr_note_t* row = &s->buffer.value;
            if (row->key < key) lo = mid + 1;
            else if (row->key > key) hi = mid;
            else {
                if (row->mapped && (!verified(s) || row->revision != s->revision)) row->mapped = 0;
                *out = *row;
                break;
            }
        }
    } else if (cap && offset < s->current.count) {
        ok = !fseek(s->in, sizeof(header_t) + offset * sizeof(record_t), SEEK_SET);
        for (size_t i = offset, n = 0; ok && n < cap && i < s->current.count; ++i) {
            if (!(ok = read_row(s, i))) break;
            folio_wr_note_t* row = &s->buffer.value;
            if (row->mapped && (!verified(s) || row->revision != s->revision)) row->mapped = 0;
            out[n++] = *row;
        }
    }
    if (ok) *total = s->current.count;
    else if (cap) memset(out, 0, cap * sizeof(*out));
    close_store(s);
    return ok && (!key || out->key == key);
}

bool folio_wr_notes_list(const char* path, const uint8_t owner[32], size_t offset,
                         folio_wr_note_t* out, size_t cap, size_t* total) {
    return lookup(path, owner, offset, 0, out, cap, total);
}

bool folio_wr_notes_get(const char* path, const uint8_t owner[32], uint64_t key, folio_wr_note_t* row) {
    size_t total;
    return key && lookup(path, owner, 0, key, row, 1, &total);
}

bool folio_wr_notes_spans(const char* path, const uint8_t owner[32], uint64_t revision,
                          folio_wr_span_t* out, size_t cap, size_t* total) {
    if (!total) return false;
    *total = 0;
    if (cap > FOLIO_WR_NOTES_MAX || (cap && !out)) return false;
    if (cap) memset(out, 0, cap * sizeof(*out));
    store_t* s = open_store(path, owner, false);
    if (!s) return false;
    bool ok = true;
    size_t n = 0;
    for (size_t i = 0; i < s->current.count; ++i) {
        if (!(ok = read_row(s, i))) break;
        folio_wr_note_t* row = &s->buffer.value;
        if (!row->mapped || row->op == FOLIO_WR_DELETE) continue;
        if (!revision) {
            if (!(ok = verified(s))) break;
            revision = s->revision;
        }
        if (row->revision != revision) continue;
        if (n < cap) out[n] = (folio_wr_span_t){row->key, row->local_start, row->local_end, row->kind};
        ++n;
    }
    if (ok) *total = n;
    else if (cap) memset(out, 0, cap * sizeof(*out));
    close_store(s);
    return ok;
}

static bool has_content(const char* text) {
    return text[strspn(text, " \r\n\t")] != 0;
}

static bool same_anchor(const folio_wr_note_t* a, const folio_wr_note_t* b) {
    return a->kind == b->kind && !strcmp(a->chapter_uid, b->chapter_uid) &&
        !strcmp(a->range, b->range) && !strcmp(a->quote, b->quote);
}

static bool same_content(const folio_wr_note_t* a, const folio_wr_note_t* b) {
    return same_anchor(a, b) && (a->kind == FOLIO_WR_HIGHLIGHT || a->is_private == b->is_private) &&
        !strcmp(a->content, b->content);
}

static bool new_key(store_t* s, folio_wr_note_t* row) {
    if (s->next.last_key == UINT64_MAX) return false;
    row->key = ++s->next.last_key;
    row->version = s->next.generation;
    memcpy(row->owner, s->next.owner, 32);
    return true;
}

bool folio_wr_notes_create(const char* path, const uint8_t owner[32], folio_wr_note_t* row) {
    if (!row || !valid_owner(owner) || !valid_kind(row->kind) ||
        (valid_owner(row->owner) && memcmp(row->owner, owner, 32)) ||
        !folio_wr_valid_text(row->quote, sizeof(row->quote)) ||
        !folio_wr_valid_text(row->content, sizeof(row->content)) ||
        (row->kind == FOLIO_WR_THOUGHT ? !has_content(row->content) : row->content[0] != 0)) return false;
    store_t* s = open_store(path, owner, true);
    if (!s) return false;
    folio_wr_note_t* edit = &s->change;
    edit->kind = row->kind;
    edit->op = FOLIO_WR_CREATE;
    edit->state = FOLIO_WR_PENDING;
    edit->is_private = 1;
    edit->local_start = row->local_start;
    edit->local_end = row->local_end;
    strcpy(edit->quote, row->quote);
    strcpy(edit->content, row->content);
    strcpy(edit->book_id, s->current.book_id);
    bool ok = (!row->book_id[0] || (memchr(row->book_id, 0, sizeof(row->book_id)) &&
              !strcmp(edit->book_id, row->book_id))) && verified(s) &&
              (!row->revision || row->revision == s->revision) && new_key(s, edit) &&
              folio_wr_map_anchor(s->map, edit, true);
    for (size_t i = 0; ok && i < s->current.count; ++i) {
        const folio_wr_note_t* old = &s->buffer.value;
        ok = read_row(s, i) && !(same_anchor(old, edit) &&
             (edit->kind == FOLIO_WR_HIGHLIGHT || !strcmp(old->content, edit->content))) &&
             write_row(s, old);
    }
    ok = ok && write_row(s, edit) && commit(s);
    if (ok) *row = *edit;
    close_store(s);
    return ok;
}

typedef enum { EDIT, DELETE_ROW, DISCARD_LOCAL, BEGIN_SEND, RECEIPT, DELETED, REJECTED } action_t;

static bool transition(store_t* s, const folio_wr_note_t* input, action_t action,
                       const char* remote_id, bool* remove) {
    folio_wr_note_t* row = &s->change;
    *row = s->buffer.value;
    if (input->version != row->version || input->kind != row->kind ||
        input->base_hash != row->base_hash || memcmp(input->owner, row->owner, 32) ||
        !memchr(input->book_id, 0, sizeof(input->book_id)) || strcmp(input->book_id, row->book_id) ||
        !memchr(input->id, 0, sizeof(input->id)) || strcmp(input->id, row->id) ||
        (row->kind == FOLIO_WR_THOUGHT && !row->is_private)) return false;
    row->version = s->next.generation;
    switch (action) {
        case EDIT:
        case DELETE_ROW:
            if (row->state > FOLIO_WR_PENDING || row->op == FOLIO_WR_DELETE) return false;
            row->state = FOLIO_WR_PENDING;
            if (action == DELETE_ROW) {
                if (row->op == FOLIO_WR_CREATE) *remove = true;
                else row->op = FOLIO_WR_DELETE;
            } else {
                if (row->kind != FOLIO_WR_THOUGHT ||
                    !folio_wr_valid_text(input->content, sizeof(input->content)) ||
                    !has_content(input->content)) return false;
                memset(row->content, 0, sizeof(row->content));
                strcpy(row->content, input->content);
                if (row->op != FOLIO_WR_CREATE) {
                    row->op = FOLIO_WR_EDIT;
                    if (fingerprint(row) == row->base_hash) {
                        row->state = FOLIO_WR_SYNCED;
                        row->op = FOLIO_WR_NONE;
                    }
                }
            }
            break;
        case DISCARD_LOCAL:
            if (row->state != FOLIO_WR_CONFLICT && !(row->state == FOLIO_WR_PENDING &&
                (row->op == FOLIO_WR_EDIT || row->op == FOLIO_WR_DELETE))) return false;
            *remove = true;
            break;
        case BEGIN_SEND:
            if (row->state != FOLIO_WR_PENDING) return false;
            if (row->op == FOLIO_WR_CREATE && (!row->mapped || !verified(s) ||
                row->revision != s->revision || !folio_wr_map_anchor(s->map, row, false))) return false;
            row->state = FOLIO_WR_UNCERTAIN;
            break;
        case RECEIPT:
            if (row->state != FOLIO_WR_UNCERTAIN || row->op != FOLIO_WR_CREATE ||
                row->id[0] || !remote_id || !identifier(remote_id, sizeof(row->id))) return false;
            strcpy(row->id, remote_id);
            break;
        case DELETED:
            if (row->state != FOLIO_WR_UNCERTAIN || row->op != FOLIO_WR_DELETE ||
                !remote_id || strcmp(row->id, remote_id)) return false;
            *remove = true;
            break;
        case REJECTED:
            if (row->state != FOLIO_WR_UNCERTAIN || (row->op == FOLIO_WR_CREATE && row->id[0])) return false;
            row->state = FOLIO_WR_PENDING;
            break;
    }
    return true;
}

static bool mutate(const char* path, const uint8_t owner[32], const folio_wr_note_t* input,
                   action_t action, const char* remote_id, folio_wr_note_t* output) {
    if (!input || !input->key || (remote_id && *remote_id &&
        !identifier(remote_id, sizeof(input->id)))) return false;
    store_t* s = open_store(path, owner, true);
    if (!s) return false;
    bool found = false, ok = true, remove = false;
    for (size_t i = 0; ok && i < s->current.count; ++i) {
        if (!(ok = read_row(s, i))) break;
        const folio_wr_note_t* old = &s->buffer.value;
        if (old->key == input->key) {
            ok = !found && transition(s, input, action, remote_id, &remove) &&
                (remove || write_row(s, &s->change));
            found = true;
        } else {
            if ((action == RECEIPT || action == DELETED) && remote_id && *remote_id &&
                old->kind == input->kind && !strcmp(old->id, remote_id)) ok = false;
            if (ok) ok = write_row(s, old);
        }
    }
    ok = ok && found && commit(s);
    if (ok && output) {
        if (remove) memset(output, 0, sizeof(*output));
        else *output = s->change;
    }
    close_store(s);
    return ok;
}

bool folio_wr_notes_edit(const char* path, const uint8_t owner[32], folio_wr_note_t* row) {
    return mutate(path, owner, row, EDIT, NULL, row);
}

bool folio_wr_notes_delete(const char* path, const uint8_t owner[32], const folio_wr_note_t* row) {
    return mutate(path, owner, row, DELETE_ROW, NULL, NULL);
}

bool folio_wr_notes_discard_change(const char* path, const uint8_t owner[32], const folio_wr_note_t* row) {
    return mutate(path, owner, row, DISCARD_LOCAL, NULL, NULL);
}

bool folio_wr_notes_begin(const char* path, const uint8_t owner[32], folio_wr_note_t* row) {
    return mutate(path, owner, row, BEGIN_SEND, NULL, row);
}

bool folio_wr_notes_receipt(const char* path, const uint8_t owner[32], folio_wr_note_t* row,
                            const char* remote_id) {
    return mutate(path, owner, row, RECEIPT, remote_id, row);
}

bool folio_wr_notes_finish(const char* path, const uint8_t owner[32], folio_wr_note_t* row,
                           bool success, const char* remote_id) {
    return mutate(path, owner, row, success ? DELETED : REJECTED, remote_id, row);
}

static bool remote_valid(const store_t* s, const folio_wr_note_t* row, uint8_t kind) {
    return (!kind || kind == row->kind) && identifier(row->id, sizeof(row->id)) &&
        (row->op == FOLIO_WR_NONE || (!kind && row->op == FOLIO_WR_DELETE)) &&
        (!valid_owner(row->owner) || !memcmp(row->owner, s->current.owner, 32)) &&
        valid_fields(row, &s->current) && (row->op == FOLIO_WR_DELETE ||
        (row->kind == FOLIO_WR_THOUGHT ? has_content(row->content) : row->quote[0] != 0));
}

static bool same_id(const folio_wr_note_t* a, const folio_wr_note_t* b) {
    return a->kind == b->kind && !strcmp(a->id, b->id);
}

static void import_remote(store_t* s, const folio_wr_note_t* src, const folio_wr_note_t* old) {
    // Copy only the transport fields, never trust a remote local key, owner,
    // cached offset, sync state, or claimed revision.
    folio_wr_note_t* dst = &s->change;
    memset(dst, 0, sizeof(*dst));
    strcpy(dst->book_id, src->book_id);
    strcpy(dst->chapter_uid, src->chapter_uid);
    strcpy(dst->id, src->id);
    strcpy(dst->range, src->range);
    strcpy(dst->quote, src->quote);
    strcpy(dst->content, src->content);
    dst->kind = src->kind;
    dst->is_private = src->is_private;
    dst->updated = src->updated;
    dst->base_hash = fingerprint(dst);
    if (old) {
        dst->key = old->key;
        dst->version = s->next.generation;
        memcpy(dst->owner, old->owner, 32);
        if (same_content(old, dst) && old->state == FOLIO_WR_SYNCED &&
            old->updated == dst->updated) dst->version = old->version;
    }
    if (dst->quote[0] && dst->range[0] && dst->chapter_uid[0]) {
        if (old && old->mapped && old->revision == s->revision && same_anchor(old, dst)) {
            dst->mapped = 1;
            dst->revision = old->revision;
            dst->local_start = old->local_start;
            dst->local_end = old->local_end;
            dst->source_hash = old->source_hash;
            dst->source_kind = old->source_kind;
            dst->source_size = old->source_size;
        } else {
            // Missing chapters or nonexact coordinates remain readable as text.
            (void)folio_wr_map_anchor(s->map, dst, false);
        }
    }
}

static bool conflict(store_t* s, folio_wr_note_t* row) {
    if (row->state != FOLIO_WR_CONFLICT) {
        row->version = s->next.generation;
        row->state = FOLIO_WR_CONFLICT;
    }
    return write_row(s, row);
}

static bool reconcile(store_t* s, folio_wr_note_t* row, const folio_wr_note_t* remote,
                      bool complete) {
    if (!remote && !complete) return write_row(s, row);
    if (row->op == FOLIO_WR_CREATE) {
        // A newly issued ID may take time to appear even on a complete read.
        if (!remote) return write_row(s, row);
        if (!row->id[0] || remote->op == FOLIO_WR_DELETE || !same_content(row, remote))
            return conflict(s, row);
        import_remote(s, remote, row);
        return write_row(s, &s->change);
    }
    if (remote && remote->updated && row->updated > remote->updated) {
        // Never let an out-of-order reply authorize a pending write.
        if (row->state == FOLIO_WR_PENDING) return conflict(s, row);
        return write_row(s, row);
    }
    if (!remote || remote->op == FOLIO_WR_DELETE) {
        if (row->state == FOLIO_WR_SYNCED ||
            (row->op == FOLIO_WR_DELETE && row->state != FOLIO_WR_CONFLICT)) return true;
        return conflict(s, row);
    }
    if (row->state == FOLIO_WR_SYNCED ||
        (row->op == FOLIO_WR_EDIT && same_content(row, remote))) {
        import_remote(s, remote, row);
        return write_row(s, &s->change);
    }
    // The server still has the original content. Preserve both the local
    // edit and its version across preflight. Never retry an ambiguous POST.
    if (remote->updated == row->updated && fingerprint(remote) == row->base_hash &&
        (row->op != FOLIO_WR_DELETE || same_content(row, remote))) return write_row(s, row);
    return conflict(s, row);
}

static bool merge_rows(const char* path, const uint8_t owner[32], uint8_t kind,
                       const folio_wr_note_t* rows, size_t count) {
    if ((count && !rows) || count > FOLIO_WR_NOTES_MAX) return false;
    store_t* s = open_store(path, owner, true);
    if (!s) return false;
    // Only this bitmap scales with a remote page. No second array of notes.
    uint8_t matched[(FOLIO_WR_NOTES_MAX + 7) / 8] = {0};
    bool ok = true, need_map = false;
    for (size_t i = 0; ok && i < count; ++i) {
        ok = (i % 16 || folio_wr_notes_continue()) && remote_valid(s, &rows[i], kind);
        if (rows[i].quote[0] && rows[i].range[0]) need_map = true;
        for (size_t j = 0; ok && j < i; ++j) ok = !same_id(&rows[i], &rows[j]);
    }
    if (ok && need_map) ok = verified(s);
    for (size_t i = 0; ok && i < s->current.count; ++i) {
        if (!(ok = read_row(s, i))) break;
        folio_wr_note_t* row = &s->buffer.value;
        if (kind && row->kind != kind) {
            ok = write_row(s, row);
            continue;
        }
        const folio_wr_note_t* remote = NULL;
        for (size_t j = 0; j < count; ++j) {
            if (row->op == FOLIO_WR_CREATE && !row->id[0]) {
                // A matching quote is not a proof of ownership of a server id.
                // Keep both records and block automatic duplicate creation.
                if (rows[j].op != FOLIO_WR_DELETE && same_anchor(row, &rows[j]) &&
                    (row->kind == FOLIO_WR_HIGHLIGHT || !strcmp(row->content, rows[j].content))) {
                    remote = &rows[j];
                    break;
                }
            } else if (same_id(row, &rows[j])) {
                remote = &rows[j];
                matched[j / 8] |= (uint8_t)(1u << (j % 8));
                break;
            }
        }
        ok = reconcile(s, row, remote, kind != 0);
    }
    for (size_t j = 0; ok && j < count; ++j) {
        if ((matched[j / 8] & (1u << (j % 8))) || rows[j].op == FOLIO_WR_DELETE) continue;
        import_remote(s, &rows[j], NULL);
        ok = new_key(s, &s->change) && write_row(s, &s->change);
    }
    ok = ok && commit(s);
    close_store(s);
    return ok;
}

bool folio_wr_notes_merge(const char* path, const uint8_t owner[32],
                          const folio_wr_note_t* page, size_t count) {
    return merge_rows(path, owner, 0, page, count);
}

bool folio_wr_notes_snapshot(const char* path, const uint8_t owner[32], uint8_t kind,
                             const folio_wr_note_t* rows, size_t count) {
    return valid_kind(kind) && merge_rows(path, owner, kind, rows, count);
}
