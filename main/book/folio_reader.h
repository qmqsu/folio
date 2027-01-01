#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "folio_font.h"

#define FOLIO_BOOK_PATH_CAP 256
#define FOLIO_BOOK_TITLE_CAP 128
#define FOLIO_LIBRARY_INITIAL_CAPACITY 128

typedef struct {
    char path[FOLIO_BOOK_PATH_CAP];
    char title[FOLIO_BOOK_TITLE_CAP];
    uint32_t size;
} folio_book_t;

typedef struct folio_reader folio_reader_t;

typedef struct {
    int margin;
    int line_gap;
    int paragraph_gap;
    bool justify;
    bool disable_indent;
    bool hide_footer;
    uint8_t underline; // off / solid / dashed
    uint8_t underline_shade;
    uint16_t viewport_width, viewport_height; // Zero uses the display dimensions.
    // Optional geometry lookup for cached WeRead illustrations.
    bool (*image_info)(const char* path, unsigned* width, unsigned* height, bool* transparent);
    bool (*draw_inline)(const char* book, const char* key, uint8_t* framebuffer, int x, int y, int size);
} folio_reader_options_t;

void folio_reader_options_default(folio_reader_options_t* options);
// Reflow preserves the byte position. Call after changing the font size as well.
bool folio_reader_set_options(folio_reader_t* reader, const folio_reader_options_t* options);

size_t folio_library_scan(folio_book_t* books, size_t capacity);
folio_reader_t* folio_reader_open(const folio_book_t* book, folio_font_t* font);
folio_reader_t* folio_reader_open_with_options(const folio_book_t* book, folio_font_t* font,
                                              const folio_reader_options_t* options);
void folio_reader_close(folio_reader_t* reader);
// Release read handles without saving to a removed volume.
void folio_reader_discard(folio_reader_t* reader);
bool folio_reader_save(folio_reader_t* reader);
/* Present the new page before persisting progress with folio_reader_save. */
bool folio_reader_turn(folio_reader_t* reader, bool next);
bool folio_reader_next(folio_reader_t* reader);
bool folio_reader_previous(folio_reader_t* reader);
void folio_reader_draw(folio_reader_t* reader, uint8_t* framebuffer);
// Move an overlay edge up to avoid splitting a laid-out line of text.
int folio_reader_overlay_top(const folio_reader_t* reader, int edge);
typedef struct {
    char key[17];
    uint16_t top, width, height; // A zero height denotes a dedicated image page.
} folio_reader_image_t;
// Center horizontally. The returned placement is valid until the next page change.
const folio_reader_image_t* folio_reader_image_at(const folio_reader_t* reader, size_t index);
const char* folio_reader_image_key(const folio_reader_t* reader);
bool folio_reader_image_size(const folio_reader_t* reader, int* width, int* height);
/* Inline annotation reference under (x,y), or NULL. Coordinates are the same
 * view space used for drawing and taps. */
// Native WeRead text only. Locations are UTF-8 bytes, end exclusive.
uint64_t folio_reader_wr_revision(const folio_reader_t* reader);
bool folio_reader_wr_native(const folio_reader_t* reader);
bool folio_reader_text_hit(const folio_reader_t* reader, int x, int y, uint32_t* start, uint32_t* end);
bool folio_reader_excerpt(folio_reader_t* reader, uint32_t start, uint32_t end, char* out, size_t cap);
void folio_reader_mark_range(const folio_reader_t* reader, uint8_t* fb, uint32_t start, uint32_t end, bool bold);
const char* folio_reader_note_at(const folio_reader_t* reader, int x, int y);
/* Annotation body for a 16-hex reference; false when the cache predates notes. */
bool folio_reader_note_text(const folio_reader_t* reader, const char* key, char* out, size_t cap);
const char* folio_reader_title(const folio_reader_t* reader);
const char* folio_reader_encoding(const folio_reader_t* reader);
uint32_t folio_reader_page_number(const folio_reader_t* reader);
// Exact chapter-relative number using the same layout as the visible page.
uint32_t folio_reader_chapter_page_number(folio_reader_t* reader);
unsigned folio_reader_percent(const folio_reader_t* reader);
unsigned folio_reader_chapter_percent(const folio_reader_t* reader);
// Incremental exact pagination. A zero total means it is still being counted.
// Does not move the visible page or change saved progress.
bool folio_reader_pagination_pending(const folio_reader_t* reader);
bool folio_reader_paginate_step(folio_reader_t* reader, unsigned budget);
uint32_t folio_reader_page_total(const folio_reader_t* reader, bool chapter);

uint32_t folio_reader_position(const folio_reader_t* reader);
/* Exact validated position within the displayed page, until the next navigation. */
uint32_t folio_reader_anchor(const folio_reader_t* reader);
bool folio_reader_seek_anchor(folio_reader_t* reader, uint32_t byte_offset);
bool folio_reader_seek(folio_reader_t* reader, uint32_t byte_offset);
bool folio_reader_seek_percent(folio_reader_t* reader, unsigned percent);

bool folio_reader_word_count(const folio_reader_t* reader, uint32_t* count);
size_t folio_reader_chapter_count(const folio_reader_t* reader);
const char* folio_reader_chapter_title(const folio_reader_t* reader, size_t index);
// Display-only context for unambiguous numbered subsections; source titles stay intact.
void folio_reader_chapter_label(const folio_reader_t* reader, size_t index, char* out, size_t capacity);
size_t folio_reader_current_chapter(const folio_reader_t* reader);
bool folio_reader_jump_chapter(folio_reader_t* reader, size_t index);

size_t folio_reader_bookmark_count(const folio_reader_t* reader);
const char* folio_reader_bookmark_title(const folio_reader_t* reader, size_t index);
uint32_t folio_reader_bookmark_position(const folio_reader_t* reader, size_t index);
bool folio_reader_is_bookmarked(const folio_reader_t* reader);
bool folio_reader_toggle_bookmark(folio_reader_t* reader);
bool folio_reader_jump_bookmark(folio_reader_t* reader, size_t index);
bool folio_reader_delete_bookmark(folio_reader_t* reader, size_t index);

// Last open failure, or last operation error on a live reader. Empty means none.
const char* folio_reader_last_error(void);
const char* folio_reader_error(const folio_reader_t* reader);
