// Keep one verified snapshot per transaction, including on long serial novels.
// Reuse the cache's original source converter and exact scalar boundaries.
#include "folio_wr_notes_map.h"

bool folio_wr_notes_continue(void) {
    cooperate();
    return !cancelled();
}

uint64_t folio_wr_notes_room(const char* id) {
    uint64_t bytes;
    return usage(id, &bytes) && bytes < FOLIO_WEREAD_BOOK_BYTES ? FOLIO_WEREAD_BOOK_BYTES - bytes : 0;
}

void* folio_wr_map_open(const char* path, uint64_t* revision) {
    manifest_t* m = open_manifest(path, NULL, 0, true);
    *revision = m ? m->checksum : 0;
    return m;
}

void folio_wr_map_close(void* context) {
    if (context) manifest_free(context);
}

bool folio_wr_valid_text(const char* text, size_t capacity) {
    size_t length = strnlen(text, capacity);
    if (length >= capacity) return false;
    for (size_t i = 0; i < length;) {
        uint32_t cp;
        size_t bytes;
        if (!scalar((const uint8_t*)text + i, length - i, &cp, &bytes) ||
            (cp < 32 && cp != '\r' && cp != '\n' && cp != '\t') || cp == 127) return false;
        i += bytes;
    }
    return true;
}

static bool wr_offset_number(const char** text, uint32_t* value, char delimiter) {
    const char* p = *text;
    if (*p < '0' || *p > '9') return false;
    uint32_t n = 0;
    do {
        n = n * 10 + (uint32_t)(*p++ - '0');
        if (n > FOLIO_WEREAD_CHAPTER_BYTES) return false;
    } while (*p >= '0' && *p <= '9');
    if (*p != delimiter) return false;
    *text = p + 1;
    *value = n;
    return true;
}

bool folio_wr_map_anchor(void* context, folio_wr_note_t* row, bool local) {
    const manifest_t* m = context;
    if (!m || !m->checksum || strcmp(row->book_id, m->book_id)) return false;
    uint32_t start = 0, first = 0, last = 0;
    if (!local) {
        const char* range = row->range;
        if (!row->quote[0] || !wr_offset_number(&range, &first, '-') ||
            !wr_offset_number(&range, &last, 0) || first >= last) return false;
    } else if (row->local_start >= row->local_end ||
               row->local_end - row->local_start >= sizeof(row->quote)) return false;
    for (size_t i = 0; i < m->count; ++i) {
        const chapter_record_t* r = &m->records[i];
        if (!r->key || !r->text_size) continue;
        bool match = local ? row->local_start >= start && row->local_end <= start + r->text_size
                           : !strcmp(row->chapter_uid, r->chapter.uid);
        if (!match) {
            start += r->text_size + 1;
            continue;
        }
        uint32_t a = 0, b = 0;
        if (local) {
            a = row->local_start - start;
            b = row->local_end - start;
            if (!map_chapter(m, r, a, false, &first) || !map_chapter(m, r, b, false, &last) ||
                first >= last) return false;
        } else if (!map_chapter(m, r, first, true, &a) ||
                   !map_chapter(m, r, last, true, &b)) return false;
        // Reject omitted markup, aliases for chapter start and ambiguous ranges.
        uint32_t x, y;
        if (a >= b || b > r->text_size || b - a >= sizeof(row->quote) ||
            !map_chapter(m, r, local ? first : a, local, &x) || x != (local ? a : first) ||
            !map_chapter(m, r, local ? last : b, local, &y) || y != (local ? b : last)) return false;
        char file[PATH_CAP], excerpt[sizeof(row->quote)];
        if (!object_path(file, m->book_id, 'b', m->body_hash)) return false;
        FILE* body = fopen(file, "rb");
        if (!body) return false;
        size_t n = b - a;
        bool ok = fseek(body, start + a, SEEK_SET) == 0 && fread(excerpt, 1, n, body) == n;
        if (fclose(body) || !ok) return false;
        excerpt[n] = 0;
        if (strlen(excerpt) != n || !folio_wr_valid_text(excerpt, sizeof(excerpt)) ||
            (row->quote[0] && strcmp(row->quote, excerpt))) return false;
        if (local) {
            strcpy(row->chapter_uid, r->chapter.uid);
            strcpy(row->quote, excerpt);
            snprintf(row->range, sizeof(row->range), "%lu-%lu", (unsigned long)first, (unsigned long)last);
        }
        row->local_start = start + a;
        row->local_end = start + b;
        row->source_hash = r->source_hash;
        row->source_kind = r->kind;
        row->source_size = r->source_size;
        row->revision = m->checksum;
        row->mapped = 1;
        return true;
    }
    return false;
}
