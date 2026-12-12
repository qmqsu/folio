#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <strings.h>

#define FOLIO_EPUB_TITLE_CAP 128

typedef struct {
    char title[FOLIO_EPUB_TITLE_CAP];
    uint32_t offset;
    uint64_t wr_source; // Native XHTML chapter object, zero for ordinary EPUB.
} folio_epub_chapter_t;

/* UTF-8 cache offsets, independent of line wrapping and font size. */
typedef struct {
    uint32_t start, end;
    uint64_t key;
} folio_note_span_t;

/* An image inside a link may also be a full illustration. Only replace it
 * with a note marker when the source identifies it as a note icon. */
static inline bool folio_note_hint(const char* value, size_t size) {
    if (size && *value == '#') { ++value; --size; }
    if (size >= 2 && (!strncasecmp(value, "fn", 2) ||
        ((*value == 'n' || *value == 'N') && value[1] >= '0' && value[1] <= '9'))) return true;
    for (size_t i = 0; i + 3 <= size; ++i) {
        if (!strncasecmp(value + i, "注", 3) || !strncasecmp(value + i, "ftn", 3) ||
            (i + 4 <= size && !strncasecmp(value + i, "note", 4))) return true;
    }
    return false;
}

typedef struct {
    char title[FOLIO_EPUB_TITLE_CAP];
    char text_path[256];
    uint64_t source_hash;
    uint32_t source_size;
    size_t chapter_count;
    folio_epub_chapter_t* chapters;
    size_t note_count;
    folio_note_span_t* notes;
} folio_epub_t;

/* Text-only EPUB 2/3 extraction. All offsets point into the generated UTF-8 file.
 * The cache filename includes the source's full CRC32. No archive entry is ever
 * extracted as a filesystem path. result must be freed with folio_epub_free(). */
bool folio_epub_prepare(const char* path, folio_epub_t* result, char* error, size_t error_cap);
void folio_epub_free(folio_epub_t* epub);
// Read a Folio-exported inline image from the EPUB. Caller frees the result.
uint8_t* folio_epub_illustration(const char* path,const char* key,size_t* size);
/* Footnote text for a 16-hex key from a resolved reference span. */
bool folio_epub_note_text(const char* text_path, const char* key, char* out, size_t cap);

/* Extracts a declared PNG/JPEG cover without converting the book text. The
 * caller owns *data and frees it with free(). Both ZIP-compressed and image
 * resource sizes are limited to 2 MiB. No cover: false with an empty error;
 * malformed/unsupported cover: false with a message. Outputs reset on failure.
 * Image decoding and pixel/dimension limits remain the caller's responsibility. */
bool folio_epub_cover(const char* path, uint8_t** data, size_t* size, char* error, size_t error_cap);

/* Reads container + OPF metadata only; does not convert text/create caches.
 * First dc:title / dc:creator, UTF-8-safe truncation. Missing fields are empty.
 * Outputs reset on error. */
bool folio_epub_metadata(const char* path, char* title, size_t title_cap,
                         char* author, size_t author_cap, char* error, size_t error_cap);
