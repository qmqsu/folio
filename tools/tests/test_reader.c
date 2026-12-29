#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "folio_reader.h"
#include "folio_epub.h"

struct folio_font { int height; };
static int screen_width = 240, screen_height = 480;
int epd_rotated_display_width(void) { return screen_width; }
int epd_rotated_display_height(void) { return screen_height; }
int folio_font_ascent(const folio_font_t* font) { return font->height * 4 / 5; }
int folio_font_line_height(const folio_font_t* font) { return font->height; }
int folio_font_pixel_height(const folio_font_t* font) { return font->height; }
void folio_font_flush_cache(folio_font_t* font) { (void)font; }
static unsigned advance_calls;
static int ideograph_width;
int folio_font_advance(folio_font_t* font, uint32_t cp, uint32_t previous) {
    (void)previous;
    ++advance_calls;
    if (ideograph_width && cp >= 0x4e00 && cp <= 0x9fff) return ideograph_width;
    return cp < 128 ? font->height / 2 : font->height;
}
bool folio_font_draw_glyph(folio_font_t* font, uint8_t* frame, int x, int y, uint32_t cp) {
    (void)font; (void)frame; (void)x; (void)y; (void)cp;
    return true;
}
static unsigned underline_pixels;
static int underline_min_x,underline_max_x;
void epd_draw_pixel(int x,int y,uint8_t color,uint8_t* frame) {
    (void)frame;assert(x>=0 && x<screen_width && y>=0 && y<screen_height);
    assert(color==0x00 || color==0xB0 || color==0x80 || color==0x40);
    if(!underline_pixels || x<underline_min_x)underline_min_x=x;
    if(!underline_pixels || x>underline_max_x)underline_max_x=x;
    ++underline_pixels;
}
static char mock_epub_path[256];
static bool mock_large_pictures;
bool folio_epub_prepare(const char* path, folio_epub_t* epub, char* error, size_t capacity) {
    (void)error; (void)capacity;
    memset(epub, 0, sizeof(*epub));
    snprintf(epub->text_path, sizeof(epub->text_path), "%s", mock_epub_path);
    snprintf(epub->title, sizeof(epub->title), "Metadata title");
    bool large = !strcmp(path, FOLIO_SD_ROOT "/books/large-toc.epub");
    epub->chapter_count = large ? 2048 : 3;
    epub->chapters = calloc(epub->chapter_count, sizeof(*epub->chapters));
    if (mock_large_pictures) {
        epub->picture_count = 2;
        epub->pictures = calloc(epub->picture_count, sizeof(*epub->pictures));
        epub->pictures[0] = (folio_picture_span_t){0, strlen("[图片] 图示"), 1};
        epub->pictures[1] = (folio_picture_span_t){400, 400 + strlen("[图片]"), 2};
    }
    for (size_t i = 0; i < epub->chapter_count; ++i) {
        epub->chapters[i].offset = large ? (uint32_t)(i / 2) * 48 + 16 : (uint32_t)i * 400;
        snprintf(epub->chapters[i].title, sizeof(epub->chapters[i].title), "Chapter %zu", i + 1);
    }
    return true;
}
void folio_epub_free(folio_epub_t* epub) { free(epub->notes); free(epub->chapters); free(epub->pictures); memset(epub, 0, sizeof(*epub)); }

// Access internal layout for geometry and transactional-failure assertions.
#include "../../main/book/folio_reader.c"
bool folio_font_set_size(folio_font_t* font, int pixel_height) { font->height = pixel_height; return true; }
int folio_font_draw_utf8(folio_font_t* font, uint8_t* frame, int x, int baseline, const char* text, uint8_t color) {
    (void)color; (void)frame;
    int drawn = 0;
    while (*text) {
        const char* next = text;
        uint32_t cp = folio_utf8_next(&next);
        folio_font_draw_glyph(font, NULL, x, baseline, cp);
        x += folio_font_advance(font, cp, 0);
        text = next; ++drawn;
    }
    return drawn;
}
bool folio_epub_note_text(const char* text_path, const char* key, char* out, size_t cap) {
    (void)text_path; (void)key;
    if (out && cap) out[0] = 0;
    return false;
}

static folio_book_t write_book(const char* filename, const void* data, size_t length) {
    folio_book_t book = {0};
    snprintf(book.path, sizeof(book.path), BOOK_DIR "/%s", filename);
    snprintf(book.title, sizeof(book.title), "%s", filename);
    book.size = (uint32_t)length;
    FILE* file = fopen(book.path, "wb");
    assert(file != NULL);
    assert(fwrite(data, 1, length, file) == length);
    assert(fclose(file) == 0);
    return book;
}
static folio_font_t font = {.height = 20};
static folio_reader_t* open_book(const folio_book_t* book) {
    folio_reader_t* reader = folio_reader_open(book, &font);
    if (reader == NULL) fprintf(stderr, "open failed: %s\n", folio_reader_last_error());
    assert(reader != NULL);
    return reader;
}
static char* novel(size_t length) {
    char* bytes = malloc(length);
    assert(bytes != NULL);
    for (size_t i = 0; i < length; ++i) bytes[i] = (char)('a' + i % 26);
    return bytes;
}
static void test_continuation_and_eof(void) {
    char* content = novel(1200);
    folio_book_t book = write_book("continuation.txt", content, 1200);
    folio_reader_t* reader = open_book(&book);
    assert(reader->page->placements[0].x == reader->options.margin + 2 * font.height);
    folio_reader_options_t options = reader->options;
    options.disable_indent = true;
    assert(folio_reader_set_options(reader, &options));
    assert(reader->page->placements[0].x == options.margin);
    options.disable_indent = false;
    assert(folio_reader_set_options(reader, &options));
    assert(reader->page->placements[0].x == options.margin + 2 * font.height);
    size_t rendered = 0;
    do {
        for (unsigned i = 0; i < reader->page->placement_count; ++i) {
            assert(reader->page->placements[i].codepoint == (uint32_t)(unsigned char)content[rendered++]);
            assert(reader->page->placements[i].x + font.height / 2 <= screen_width - reader->options.margin);
        }
        if (folio_reader_page_number(reader) > 1) assert(reader->page->placements[0].x == reader->options.margin);
    } while (folio_reader_next(reader));
    assert(rendered == 1200);
    assert(folio_reader_percent(reader) == 100);
    folio_reader_close(reader);
    free(content);
}
static void test_uniform_paragraph_indent(void) {
    const char text[] = "A\r\n　　B\n    C\n\t　 D\n\u00a0\u2003\u202f\u200bE\n　F　G\n　第一章\nH";
    folio_book_t book = write_book("mixed-indent.txt", text, strlen(text));
    folio_reader_t* reader = open_book(&book);
    const int left = reader->options.margin;
    assert(reader->page->line_count == 8);
    for (unsigned i = 0; i < 6; ++i) {
        const line_layout_t* line = &reader->page->lines[i];
        const glyph_placement_t* first = &reader->page->placements[line->first];
        assert(first->codepoint == 'A' + i && first->x == left + 2 * font.height);
        assert(first->start == (uint32_t)(strchr(text, 'A' + i) - text) && first->end == first->start + 1);
    }
    assert(reader->page->lines[5].count == 3);
    assert(reader->page->placements[reader->page->lines[5].first + 1].codepoint == 0x3000);
    assert(reader->page->lines[6].heading && reader->page->lines[6].start_x == left);
    assert(reader->page->placements[reader->page->lines[6].first].codepoint == 0x7b2c);
    assert(reader->page->lines[7].start_x == left + 2 * font.height);
    folio_reader_options_t options = reader->options;
    options.disable_indent = true;
    assert(folio_reader_set_options(reader, &options));
    assert(reader->page->placements[0].x == left);
    assert(reader->page->placements[1].codepoint == 0x3000 && reader->page->placements[1].x == left);
    assert(reader->page->placements[3].codepoint == 'B' && reader->page->placements[3].x == left + 2 * font.height);
    ideograph_width = font.height - 3;
    options.disable_indent = false;
    assert(folio_reader_set_options(reader, &options));
    assert(reader->page->lines[1].start_x == left + 2 * ideograph_width);
    folio_reader_close(reader);
    ideograph_width = 0;

    // The first line fits exactly ten letters before wrapping at the space.
    const char wrap[] = "　　abcdefghij z";
    book = write_book("wrap-indent.txt", wrap, strlen(wrap));
    reader = open_book(&book);
    assert(reader->page->line_count == 2 && reader->page->lines[1].start_x == left);
    assert(reader->page->placements[10].codepoint == ' ' && reader->page->placements[10].x == left);
    folio_reader_close(reader);

    // Reflowing a continuation must not move the saved position to an earlier page.
    char* content = novel(1200);
    book = write_book("reflow-indent.txt", content, 1200);
    free(content);
    reader = open_book(&book);
    assert(folio_reader_next(reader));
    uint32_t anchor = folio_reader_position(reader);
    assert(anchor && reader->page->placements[0].x == left);
    options = reader->options;
    options.disable_indent = true;
    assert(folio_reader_set_options(reader, &options));
    assert(folio_reader_position(reader) < anchor && folio_reader_anchor(reader) == anchor);
    options.disable_indent = false;
    assert(folio_reader_set_options(reader, &options));
    assert(folio_reader_position(reader) == anchor && reader->page->placements[0].x == left);
    folio_reader_close(reader);

    const unsigned char gbk[] = {0xA1, 0xA1, 0xA1, 0xA1, 0xD6, 0xD0, 0xCE, 0xC4};
    book = write_book("gbk-indent.txt", gbk, sizeof(gbk));
    reader = open_book(&book);
    assert(reader->page->placements[0].codepoint == 0x4e2d && reader->page->placements[0].start == 4);
    assert(reader->page->placements[0].x == left + 2 * font.height);
    folio_reader_close(reader);
}
static void test_indent_cache_upgrade(void) {
    char text[2048] = "";
    for (unsigned i = 0; i < 40; ++i) strcat(text, "　　甲乙丙丁戊\n");
    folio_book_t book = write_book("indent-cache.txt", text, strlen(text));
    folio_reader_t* reader = open_book(&book);
    assert(folio_reader_next(reader) && folio_reader_toggle_bookmark(reader));
    uint32_t position = folio_reader_position(reader);
    assert(reader->page->paragraph_start && reader->page->placements[0].start == position + 6);
    char path[sizeof(reader->progress_path) + 4];
    layout_path(reader, path, sizeof(path));
    folio_reader_close(reader);

    // An intact LAY6 cache can carry obsolete page numbers even with the same font and source.
    FILE* cache = fopen(path, "r+b");
    layout_header_t header;
    assert(cache && fread(&header, sizeof(header), 1, cache) == 1 && !header.count && !header.chapters);
    header.magic = 0x3659414Cu;
    header.page_number = 8;
    uint64_t sum = hash_update(UINT64_C(14695981039346656037), (const uint8_t*)&header, sizeof(header));
    rewind(cache);
    assert(fwrite(&header, sizeof(header), 1, cache) == 1 && fwrite(&sum, sizeof(sum), 1, cache) == 1);
    assert(!fclose(cache));
    reader = open_book(&book);
    assert(folio_reader_page_number(reader) == 2 && folio_reader_position(reader) == position);
    assert(folio_reader_is_bookmarked(reader) && folio_reader_bookmark_position(reader, 0) == position);
    assert(reader->page->placements[0].x == reader->options.margin + 2 * font.height);
    folio_reader_close(reader);
}
static void test_weread_paragraph_indent(void) {
    const folio_weread_chapter_t chapter = {"body", "第一章"};
    const char text[] = "第一章\n　　甲乙。\n　 丙";
    char error[128];
    folio_book_t book = {0};
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("indent", "Indent", "", &chapter, 1, error, sizeof(error));
    assert(writer && folio_weread_cache_write_chapter(writer, 0, (const uint8_t*)text, strlen(text),
                                                       FOLIO_WEREAD_TEXT, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    folio_weread_cache_close(writer);
    folio_reader_t* reader = open_book(&book);
    assert(reader->page->title_index && reader->page->line_count == 2);
    const int left = reader->options.margin;
    const glyph_placement_t* first = &reader->page->placements[0];
    assert(first->codepoint == 0x7532 && first->x == left + 2 * font.height);
    uint32_t start, end;
    assert(!folio_reader_text_hit(reader, left, first->baseline - 1, &start, &end));
    assert(folio_reader_text_hit(reader, first->x, first->baseline - 1, &start, &end));
    assert(start == strlen("第一章\n　　") && end == start + strlen("甲"));
    assert(folio_reader_seek_anchor(reader, start) && folio_reader_toggle_bookmark(reader));
    folio_reader_options_t options = reader->options;
    options.disable_indent = true;
    assert(folio_reader_set_options(reader, &options));
    assert(reader->page->placements[0].codepoint == 0x3000 && reader->page->placements[0].x == left);
    assert(reader->page->placements[2].codepoint == 0x7532 && reader->page->placements[2].start == start);
    assert(reader->page->placements[reader->page->lines[1].first].codepoint == 0x3000);
    assert(folio_reader_anchor(reader) == start && folio_reader_is_bookmarked(reader));
    folio_reader_close(reader);
    reader = open_book(&book);
    assert(folio_reader_anchor(reader) == start && folio_reader_is_bookmarked(reader));
    char excerpt[16];
    assert(folio_reader_excerpt(reader, start, end, excerpt, sizeof(excerpt)) && !strcmp(excerpt, "甲"));
    folio_reader_close(reader);
}
static void test_restart_and_previous(void) {
    // The immersive layout fits more text per page. Keep enough source for at
    // least 130 pages so this still crosses two 64-page checkpoint boundaries.
    const size_t content_length = 32000;
    char* content = novel(content_length);
    folio_book_t book = write_book("restart.txt", content, content_length);
    folio_reader_t* reader = open_book(&book);
    uint32_t offsets[130];
    for (unsigned i = 0; i < 130; ++i) {
        offsets[i] = folio_reader_position(reader);
        if (i != 129) assert(folio_reader_next(reader));
    }
    assert(folio_reader_toggle_bookmark(reader));
    folio_reader_close(reader);
    reader = open_book(&book);
    assert(folio_reader_page_number(reader) == 130);
    assert(folio_reader_position(reader) == offsets[129]);
    assert(folio_reader_bookmark_count(reader) == 1);
    for (int i = 128; i >= 0; --i) {
        assert(folio_reader_previous(reader));
        assert(folio_reader_page_number(reader) == (uint32_t)i + 1);
        assert(folio_reader_position(reader) == offsets[i]);
    }
    assert(!folio_reader_previous(reader));
    assert(folio_reader_jump_bookmark(reader, 0));
    assert(folio_reader_position(reader) == offsets[129]);
    assert(folio_reader_delete_bookmark(reader, 0));
    folio_reader_close(reader);
    reader = open_book(&book);
    assert(folio_reader_bookmark_count(reader) == 0);
    folio_reader_close(reader);
    // Replacing a book by equally many different bytes must discard old progress.
    memset(content, 'Z', content_length);
    book = write_book("restart.txt", content, content_length);
    reader = open_book(&book);
    assert(folio_reader_page_number(reader) == 1);
    assert(folio_reader_bookmark_count(reader) == 0);
    folio_reader_close(reader);
    free(content);
}
static void test_torn_slot(void) {
    char* content = novel(2000);
    folio_book_t book = write_book("torn.txt", content, 2000);
    folio_reader_t* reader = open_book(&book);
    assert(folio_reader_next(reader));
    uint32_t previous = folio_reader_position(reader);
    assert(folio_reader_next(reader));
    char path[sizeof(reader->progress_path) + 4];
    snprintf(path, sizeof(path), "%s.%d", reader->progress_path, reader->active_slot);
    FILE* corrupt = fopen(path, "wb");
    assert(corrupt != NULL && fwrite("bad", 1, 3, corrupt) == 3);
    fclose(corrupt);
    folio_reader_close(reader);
    reader = open_book(&book);
    assert(folio_reader_position(reader) == previous);
    folio_reader_close(reader);
    free(content);
}
static void test_unreadable_progress_slot(void) {
    char* content = novel(2000);
    folio_book_t book = write_book("unreadable.txt", content, 2000);
    free(content);
    folio_reader_t* reader = open_book(&book);
    assert(folio_reader_next(reader) && folio_reader_toggle_bookmark(reader));
    uint32_t saved = folio_reader_position(reader);
    char slot[sizeof(reader->progress_path) + 4], backup[sizeof(slot) + 8];
    snprintf(slot, sizeof(slot), "%s.%d", reader->progress_path, reader->active_slot);
    snprintf(backup, sizeof(backup), "%s.backup", slot);
    folio_reader_close(reader);
    // A card I/O error is not a torn slot. The older slot lacks the bookmark.
    assert(rename(slot, backup) == 0 && mkdir(slot, 0700) == 0);
    assert(!folio_reader_open(&book, &font) && *folio_reader_last_error());
    assert(rmdir(slot) == 0 && rename(backup, slot) == 0);
    reader = open_book(&book);
    assert(folio_reader_position(reader) == saved && folio_reader_is_bookmarked(reader));
    folio_reader_close(reader);
}
static void test_layout_key_uses_body_font(void) {
    char* content = novel(32000);
    folio_book_t book = write_book("body-font.txt", content, 32000);
    free(content);
    folio_reader_t* reader = open_book(&book);
    for (unsigned i = 0; i < 80; ++i) assert(folio_reader_turn(reader, true));
    uint32_t saved = folio_reader_position(reader);
    while (folio_reader_paginate_step(reader, 4)) {}
    uint32_t total = folio_reader_page_total(reader, false);
    assert(total > 81);
    // Menus and the footer reuse the same font before the deferred save.
    assert(folio_font_set_size(&font, 28));
    advance_calls = 0;
    assert(folio_reader_save(reader));
    folio_reader_close(reader);
    unsigned save_calls = advance_calls;
    assert(folio_font_set_size(&font, 20));
    reader = open_book(&book);
    assert(folio_reader_position(reader) == saved && folio_reader_page_number(reader) == 81);
    assert(folio_reader_page_total(reader, false) == total);
    assert(!folio_reader_pagination_pending(reader));
    assert(save_calls == 0);
    folio_reader_close(reader);
    // A real body font size change still invalidates the old checkpoints.
    assert(folio_font_set_size(&font, 28));
    reader = open_book(&book);
    assert(folio_reader_page_total(reader, false) == 0);
    assert(folio_reader_pagination_pending(reader));
    assert(folio_reader_anchor(reader) == saved && folio_reader_page_number(reader) > 81);
    folio_reader_close(reader);
    assert(folio_font_set_size(&font, 20));
}
static void test_picture_cache_upgrade(void) {
    char* content = novel(1200);
    const char first[] = "[图片] 图示\n[图片]\n";
    const char second[] = "[图片]\nAfter";
    memcpy(content, first, strlen(first));
    memcpy(content + 400, second, strlen(second));
    folio_book_t cache = write_book("picture-cache.txt", content, 1200);
    free(content);
    snprintf(mock_epub_path, sizeof(mock_epub_path), "%s", cache.path);
    folio_book_t book = write_book("picture-cache.epub", "zip", 3);
    folio_reader_t* reader = open_book(&book);
    assert(!folio_reader_image_key(reader) && folio_reader_jump_chapter(reader, 2));
    assert(folio_reader_toggle_bookmark(reader));
    assert(folio_reader_seek_anchor(reader, 404));
    uint64_t hash = reader->text_hash;
    folio_reader_close(reader);

    mock_large_pictures = true;
    reader = open_book(&book);
    assert(reader->text_hash == hash && folio_reader_anchor(reader) == 404);
    assert(folio_reader_image_key(reader) && !strcmp(folio_reader_image_key(reader), "0000000000000002"));
    assert(folio_reader_next(reader) && reader->page->placements[0].codepoint == 'A');
    assert(folio_reader_bookmark_count(reader) == 1 && folio_reader_bookmark_position(reader, 0) == 800);
    assert(folio_reader_jump_bookmark(reader, 0) && folio_reader_position(reader) == 800);
    assert(folio_reader_jump_chapter(reader, 0) && folio_reader_image_key(reader));
    assert(!strcmp(folio_reader_image_key(reader), "0000000000000001"));
    assert(folio_reader_next(reader) && !folio_reader_image_key(reader));
    assert(reader->page->placements[0].codepoint == '['); // Literal text, not an indexed picture.
    assert(folio_reader_previous(reader) && folio_reader_image_key(reader));
    folio_reader_close(reader);
    mock_large_pictures = false;
}
static void test_large_toc(void) {
    // Two TOC entries per byte position, plus a short unlisted preface.
    const unsigned length = 1024 * 48 + 16;
    char* content = novel(length);
    folio_book_t cache = write_book("large-toc.txt", content, length);
    free(content);
    snprintf(mock_epub_path, sizeof(mock_epub_path), "%s", cache.path);
    folio_book_t book = write_book("large-toc.epub", "zip", 3);
    folio_reader_t* reader = open_book(&book);
    assert(folio_reader_chapter_count(reader) == 2048);
    assert(folio_reader_current_chapter(reader) == SIZE_MAX && reader->page->end == 16);
    assert(folio_reader_pagination_pending(reader));
    while (folio_reader_paginate_step(reader, 4)) {}
    assert(!folio_reader_pagination_pending(reader) && folio_reader_page_total(reader, false) == 1025);
    for (unsigned i = 0; i < 1024; ++i) {
        // A recycled scratch page may still contain the previous page's payload.
        memset(reader->scratch, 0xa5, sizeof(*reader->scratch));
        assert(folio_reader_turn(reader, true));
        assert(folio_reader_current_chapter(reader) == 2 * i + 1);
        assert(reader->page->title_index == 2 * i + 1);
        assert(reader->page->start == 16 + 48 * i && reader->page->end == 16 + 48 * (i + 1));
        assert(reader->page->placement_count == 48 && !folio_reader_image_key(reader));
        assert(!reader->page->placements[47].note_key);
        assert(folio_reader_page_total(reader, true) == 1 && folio_reader_chapter_percent(reader) == 100);
    }
    assert(!folio_reader_turn(reader, true));
    assert(folio_reader_jump_chapter(reader, 1024));
    assert(folio_reader_current_chapter(reader) == 1025);
    folio_reader_close(reader);
}
static void test_failed_read_preserves_page(void) {
    char* content = novel(2000);
    folio_book_t book = write_book("io.txt", content, 2000);
    folio_reader_t* reader = open_book(&book);
    uint32_t position = folio_reader_position(reader);
    size_t layout_size = sizeof(*reader->page);
    page_layout_t* before = malloc(layout_size);
    memcpy(before, reader->page, layout_size);
    // A real file error: replacing the open stream with a directory produces EISDIR.
    fclose(reader->file);
    reader->file = fopen(BOOK_DIR, "rb");
    assert(reader->file != NULL);
    assert(!folio_reader_next(reader));
    assert(folio_reader_position(reader) == position);
    assert(memcmp(before, reader->page, layout_size) == 0);
    assert(folio_reader_error(reader)[0] != 0);
    assert(folio_reader_pagination_pending(reader));
    assert(!folio_reader_paginate_step(reader, 1) && !folio_reader_pagination_pending(reader));
    folio_reader_close(reader);
    free(before); free(content);
}
static void test_save_failure_and_bookmark_limit(void) {
    char* content = novel(12000);
    folio_book_t book = write_book("save-failure.txt", content, 12000);
    folio_reader_t* reader = open_book(&book);
    char inactive[sizeof(reader->progress_path) + 4];
    snprintf(inactive, sizeof(inactive), "%s.%d", reader->progress_path, reader->active_slot == 0 ? 1 : 0);
    assert(mkdir(inactive, 0700) == 0);
    // The inactive target cannot be overwritten; current bookmark state rolls back.
    assert(!folio_reader_toggle_bookmark(reader));
    assert(folio_reader_bookmark_count(reader) == 0);
    assert(folio_reader_error(reader)[0] != 0);
    assert(folio_reader_next(reader));
    assert(!folio_reader_save(reader));
    uint32_t pending_position = folio_reader_position(reader);
    assert(rmdir(inactive) == 0);
    assert(folio_reader_save(reader));
    for (unsigned i = 0; i < BOOKMARK_LIMIT; ++i) {
        assert(folio_reader_toggle_bookmark(reader));
        assert(folio_reader_next(reader));
    }
    assert(folio_reader_bookmark_count(reader) == BOOKMARK_LIMIT);
    assert(!folio_reader_toggle_bookmark(reader));
    assert(folio_reader_bookmark_count(reader) == BOOKMARK_LIMIT);
    assert(folio_reader_jump_bookmark(reader, 0));
    assert(folio_reader_position(reader) == pending_position);
    assert(folio_reader_toggle_bookmark(reader));
    assert(folio_reader_bookmark_count(reader) == BOOKMARK_LIMIT - 1);
    folio_reader_close(reader);
    free(content);
}
static void test_bom_gbk_and_punctuation(void) {
    const unsigned char bom[] = {0xEF, 0xBB, 0xBF, 'A', 0xFF, 'B'};
    folio_book_t book = write_book("bom.txt", bom, sizeof(bom));
    folio_reader_t* reader = open_book(&book);
    assert(folio_reader_position(reader) == 3);
    assert(strcmp(folio_reader_encoding(reader), "UTF-8") == 0);
    assert(reader->page->placements[1].codepoint == 0xFFFD);
    folio_reader_close(reader);
    const unsigned char gbk[] = {0xD6, 0xD0, 0xCE, 0xC4};
    book = write_book("gbk.txt", gbk, sizeof(gbk));
    reader = open_book(&book);
    uint32_t words;
    assert(folio_reader_word_count(reader,&words) && words==2);
    assert(strcmp(folio_reader_encoding(reader), "GBK") == 0);
    assert(reader->page->placements[0].codepoint == 0x4E2D);
    folio_reader_close(reader);
    const char mixed[]="中文， hello world! 123";
    book=write_book("words.txt",mixed,strlen(mixed));reader=open_book(&book);
    assert(folio_reader_word_count(reader,&words) && words==5);folio_reader_close(reader);
    const char* punctuation = "甲乙丙（丁戊），己庚。甲乙丙（丁戊），己庚。甲乙丙（丁戊），己庚。";
    book = write_book("punctuation.txt", punctuation, strlen(punctuation));
    reader = open_book(&book);
    do {
        for (unsigned i = 0; i < reader->page->line_count; ++i) {
            line_layout_t* line = &reader->page->lines[i];
            assert(!folio_is_closing_punctuation(reader->page->placements[line->first].codepoint));
            assert(!folio_is_opening_punctuation(reader->page->placements[line->first + line->count - 1].codepoint));
        }
    } while (folio_reader_next(reader));
    folio_reader_close(reader);
}
static void test_reflow_seek_epub(void) {
    char* content = novel(8000);
    folio_book_t book = write_book("reflow.txt", content, 8000);
    folio_reader_t* reader = open_book(&book);
    assert(folio_reader_seek_percent(reader, 60));
    uint32_t position = folio_reader_position(reader);
    uint32_t exact = position + 3;
    assert(folio_reader_seek_anchor(reader, exact) && folio_reader_anchor(reader) == exact);
    assert(folio_reader_position(reader) == position);
    folio_reader_options_t options = reader->options;
    options.margin = 24; options.line_gap = 4; options.justify = false;
    font.height = 24;
    assert(folio_reader_set_options(reader, &options));
    assert(reader->page->start <= exact && reader->page->end > exact && folio_reader_anchor(reader) == exact);
    folio_reader_options_t wide=options;
    wide.viewport_width=screen_height;
    wide.viewport_height=screen_width;
    assert(folio_reader_set_options(reader,&wide) && folio_reader_anchor(reader)==exact);
    folio_reader_close(reader);
    reader=folio_reader_open_with_options(&book,&font,&wide);
    assert(reader && reader->page->start<=exact && exact<reader->page->end && folio_reader_anchor(reader)==exact);
    assert(folio_reader_next(reader) && folio_reader_anchor(reader) == folio_reader_position(reader));
    assert(folio_reader_previous(reader) && folio_reader_anchor(reader) == folio_reader_position(reader));
    assert(folio_reader_seek_percent(reader, 100));
    assert(folio_reader_percent(reader) == 100);
    folio_reader_close(reader);
    font.height = 20;
    folio_book_t cache = write_book("mock-cache.txt", content, 8000);
    snprintf(mock_epub_path, sizeof(mock_epub_path), "%s", cache.path);
    book = write_book("mock.epub", "mock zip identity", 17);
    reader = open_book(&book);
    assert(strcmp(folio_reader_title(reader), "Metadata title") == 0);
    assert(folio_reader_chapter_count(reader) == 3);
    assert(folio_reader_jump_chapter(reader, 2));
    assert(reader->page->start == 800 && reader->page->end > 800);
    assert(folio_reader_current_chapter(reader) == 2);
    assert(folio_reader_chapter_page_number(reader) == 1);
    uint32_t chapter_start_page=folio_reader_page_number(reader);
    assert(folio_reader_next(reader));
    assert(folio_reader_chapter_page_number(reader) == 2);
    assert(folio_reader_page_number(reader) == chapter_start_page+1);
    assert(folio_reader_previous(reader));
    assert(folio_reader_chapter_page_number(reader) == 1);
    assert(folio_reader_seek_percent(reader,90));
    assert(folio_reader_chapter_page_number(reader) == folio_reader_page_number(reader)-chapter_start_page+1);
    assert(folio_reader_set_options(reader,&options));
    assert(folio_reader_chapter_page_number(reader) > 0);
    assert(folio_reader_jump_chapter(reader,2));
    assert(folio_reader_chapter_page_number(reader) == 1);
    options.line_gap=8;assert(folio_reader_set_options(reader,&options));
    assert(folio_reader_jump_chapter(reader,2));
    position=folio_reader_position(reader);uint32_t page=folio_reader_page_number(reader);
    while(folio_reader_paginate_step(reader,3)){}
    assert(folio_reader_position(reader)==position && folio_reader_page_number(reader)==page);
    uint32_t total=folio_reader_page_total(reader,false),chapter_total=folio_reader_page_total(reader,true);
    assert(total>chapter_total && chapter_total>1 && folio_reader_chapter_percent(reader)==0);
    assert(folio_reader_seek_percent(reader,100));
    assert(folio_reader_page_number(reader)==total && folio_reader_chapter_page_number(reader)==chapter_total);
    assert(folio_reader_chapter_percent(reader)==100);
    options=reader->options;options.underline=1;options.underline_shade=2;
    assert(folio_reader_set_options(reader,&options));
    assert(folio_reader_page_total(reader,false)==total); // Decoration does not repaginate.
    uint8_t frame=0;underline_pixels=0;folio_reader_draw(reader,&frame);unsigned solid=underline_pixels;assert(solid>0);
    assert(underline_min_x==reader->options.margin && underline_max_x==screen_width-reader->options.margin-1);
    options.underline=2;assert(folio_reader_set_options(reader,&options));
    underline_pixels=0;folio_reader_draw(reader,&frame);assert(underline_pixels>0 && underline_pixels<solid);
    options.hide_footer=true;assert(folio_reader_set_options(reader,&options));assert(!folio_reader_page_total(reader,false));
    while(folio_reader_paginate_step(reader,4)){}
    assert(folio_reader_page_total(reader,false)<=total);
    assert(folio_reader_toggle_bookmark(reader));
    assert(folio_reader_bookmark_count(reader) == 1);
    folio_reader_close(reader);
    free(content);
}
static void test_note_reflow(void) {
    const folio_weread_chapter_t chapter = {"n", "Notes"};
    char raw[4096] = "<body><p>";
    for (unsigned i = 0; i < 20; ++i) {
        char tag[96];
        snprintf(tag, sizeof(tag), "<span data-wr-footnote='label%u'>*</span>", i);
        strcat(raw, tag);
    }
    strcat(raw, "<a href='#long'>");
    size_t used = strlen(raw);
    memset(raw + used, 'x', 260); raw[used + 260] = 0;
    strcat(raw, "</a>末<span data-wr-footernote='最后一次'/><a href='#fig1'><img src='pic.jpg'/></a></p>"
                "<p id='fig1'>插图</p><p id='long'>跨页</p></body>");
    folio_book_t book = {0}; char error[128], text[64];
    folio_weread_cache_writer_t* w = folio_weread_cache_begin("notePages", "Notes", "", &chapter, 1, error, sizeof(error));
    assert(w && folio_weread_cache_write_chapter(w, 0, (const uint8_t*)raw, strlen(raw), FOLIO_WEREAD_XHTML, error, sizeof(error)));
    assert(folio_weread_cache_publish(w, book.path, sizeof(book.path), error, sizeof(error)));
    folio_weread_cache_close(w);
    folio_reader_t* reader = open_book(&book);
    unsigned labels = 0, letters = 0, marker = 0, picture = 0;
    do {
        if (folio_reader_image_key(reader)) ++picture;
        const page_layout_t* page = reader->page;
        for (size_t j = 0; j < page->line_count; ++j) {
            const line_layout_t* line = &page->lines[j];
            for (unsigned i = 0; i < line->count; ++i) {
                const glyph_placement_t* g = &page->placements[line->first + i];
                if (g->codepoint != '*' && g->codepoint != 'x' && g->codepoint != 0x6ce8) continue;
                const char* key = folio_reader_note_at(reader, line_glyph_x(reader, line, i) + 4, g->baseline - 4);
                assert(key);
                if (g->codepoint == 'x' && ++letters != 1 && i) continue;
                assert(folio_reader_note_text(reader, key, text, sizeof(text)));
                if (g->codepoint == '*') {
                    char expected[32];
                    snprintf(expected, sizeof(expected), "label%u", labels++);
                    assert(!strcmp(text, expected));
                } else if (g->codepoint == 'x') assert(!strcmp(text, "跨页"));
                else { assert(!strcmp(text, "最后一次")); ++marker; }
            }
        }
    } while (folio_reader_next(reader));
    assert(!*folio_reader_error(reader) && labels == 20 && letters == 260 && marker == 1 && picture == 1);
    folio_reader_close(reader);
}
static char fixture_map[256], fixture_chart[256];
static bool fixture_info(const char* file, unsigned* w, unsigned* h, bool* transparent) {
    *transparent = !strcmp(file, fixture_map);
    bool glyph = !*transparent && strcmp(file, fixture_chart);
    *w = glyph ? 83 : 1500;
    *h = glyph ? 78 : 643;
    return true;
}
static unsigned glyph_images;
static bool draw_fixture(const char* book, const char* key, uint8_t* framebuffer, int x, int y, int size) {
    assert(book && strlen(key) == 16 && framebuffer);
    assert(size > 0 && size <= font.height && x >= 0 && y >= 0 && x + size <= screen_width && y + size <= screen_height);
    ++glyph_images;
    return true;
}
static bool write_fixture(void* ctx, const char* url, const char* key) {
    char path[256], name[32];
    snprintf(name, sizeof(name), "img-%s.png", key);
    assert(folio_wr_aux(ctx, name, path, sizeof(path)));
    // Use real image bytes for cache validation. Only layout metadata is mocked.
    if (strstr(url, "map")) strcpy(fixture_map, path);
    if (strstr(url, "chart")) strcpy(fixture_chart, path);
    char fixture[1024];
    const char* test_file = __FILE__;
    const char* base = strrchr(test_file, '/');
    assert(base);
    snprintf(fixture, sizeof(fixture), "%.*s/fixtures/ui-cover-light.png", (int)(base - test_file), test_file);
    FILE* source = fopen(fixture, "rb");
    FILE* f = fopen(path, "wb");
    assert(source && f);
    unsigned char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), source))) assert(fwrite(buf, 1, n, f) == n);
    assert(!ferror(source) && !fclose(source) && !fclose(f));
    return true;
}
static void test_opening_decoration_and_media(void) {
    const folio_weread_chapter_t toc[] = {
        {"a", "十五"}, {"b", "第一部分 春天"}, {"c", "第二章 早春"}, {"d", "第三章"},
        {"e", "第四节 夜"}, {"f", "第五章"}, {"g", "第六章"}, {"h", "第七章 夜"},
        {"i", "第八章 春天里我们一起去看远处的山"}, {"j", "图例"}, {"k", "图字"},
        {"l", "十六"}, {"m", "十七"}, {"n", "十八"}
    };
    const char* raw[] = {
        "<body><p>■■■</p><h2>十五</h2><p>正文</p></body>",
        "<body>\n   \n  <img src='map.png'/><h1>第一部分</h1><p>春天</p><p>内容</p></body>",
        "<body>  \n　\u200b<h2>第 2 章</h2><p>原文。</p></body>",
        "<body>\n   \n  <p>原文。</p></body>",
        "<body><h2>第四节</h2><p>夜</p><p>正文。</p></body>",
        "<body><p>第五章的故事要从昨天讲起。</p></body>",
        "<body>\n <h2>第六章</h2><p>甲</p><img src='one.jpg'/><img src='two.jpg'/><p>乙</p></body>",
        "<body><h1>第七章 夜<span data-wr-footernote='标题注释'></span></h1><p>正文</p></body>",
        "<body><h2>第八章 春天里我们一起去看远处的山</h2><p>正文</p></body>",
        "<body><span data-wr-footernote='图解'/><img src='chart.png'/><p>题</p></body>",
        "<body><p>南山曰<img src='han.png'/>山[1]。<img src='han2.png'/>末</p><p>【注释】</p><p>[1]山名</p></body>",
        "<body><h2>十六</h2><p>■ ■ ■</p><p>正</p><p>■■■</p><p>文</p></body>",
        "<body><p>■■■正文</p><h2>十七</h2></body>",
        "<body><h2>十八</h2><p><span data-wr-footernote='示例'>■■■</span></p><p>文字</p></body>"
    };
    char error[192]; folio_book_t book = {0};
    size_t count = sizeof(toc) / sizeof(*toc);
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("layout", "Layout", "", toc, count, error, sizeof(error));
    assert(writer);
    for (size_t i = 0; i < count; ++i)
        assert(folio_weread_cache_write_chapter(writer, i, (const uint8_t*)raw[i], strlen(raw[i]), FOLIO_WEREAD_XHTML, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    assert(folio_weread_cache_images(writer, 1, write_fixture, book.path));
    assert(folio_weread_cache_images(writer, 9, write_fixture, book.path));
    assert(folio_weread_cache_images(writer, 10, write_fixture, book.path));
    folio_weread_cache_close(writer);
    folio_reader_t* reader = open_book(&book);
    assert(!reader->page->title_index && reader->page->placement_count == 4);
    assert(reader->page->lines[0].heading && reader->page->placements[0].codepoint == 0x5341);
    assert(folio_reader_jump_chapter(reader, 1));
    assert(reader->page->start == reader->epub.chapters[1].offset && !reader->page->placement_count);
    assert(folio_reader_image_key(reader) && strlen(folio_reader_image_key(reader)) == 16);
    assert(folio_reader_next(reader) && reader->page->placements[0].codepoint == 0x7b2c);
    assert(folio_reader_previous(reader) && folio_reader_image_key(reader));
    assert(folio_reader_jump_chapter(reader, 2));
    assert(!reader->page->title_index && reader->page->lines[0].heading);
    assert(folio_reader_jump_chapter(reader, 3));
    assert(reader->page->title_index == 4 && reader->page->placements[0].codepoint == 0x539f);
    assert(folio_reader_jump_chapter(reader, 4));
    assert(reader->page->title_index == 5 && reader->page->placements[0].codepoint == 0x6b63);
    assert(folio_reader_jump_chapter(reader, 5));
    assert(reader->page->placements[0].codepoint == 0x7b2c && reader->page->placement_count == 13);
    assert(folio_reader_jump_chapter(reader, 6));
    assert(reader->page->title_index == 7 && reader->page->placements[0].codepoint == 0x7532);
    assert(folio_reader_next(reader) && folio_reader_image_key(reader));
    char first[17]; strcpy(first, folio_reader_image_key(reader));
    assert(folio_reader_next(reader) && folio_reader_image_key(reader) && strcmp(first, folio_reader_image_key(reader)));
    assert(folio_reader_next(reader) && reader->page->placements[0].codepoint == 0x4e59);
    assert(folio_reader_next(reader) && !reader->page->title_index);
    bool found = false;
    for (unsigned i = 0; i < reader->page->placement_count; ++i)
        if (reader->page->placements[i].note_key) found = true;
    assert(found);
    assert(folio_reader_next(reader) && !reader->page->title_index && reader->page->placement_count >= 18);
    folio_reader_options_t options = reader->options;
    options.image_info = fixture_info;
    options.draw_inline = draw_fixture;
    assert(folio_reader_set_options(reader, &options));
    assert(folio_reader_jump_chapter(reader, 1) && !folio_reader_image_key(reader));
    assert(reader->page->start == reader->epub.chapters[1].offset);
    assert(reader->page->placements[0].codepoint == 0x7b2c);
    assert(folio_reader_jump_chapter(reader, 9));
    int w, h;
    assert(folio_reader_image_size(reader, &w, &h) && w == screen_width - 2 * options.margin && h == 643 * w / 1500);
    assert(reader->page->placements[0].baseline > TOP_MARGIN + h && reader->page->placements[0].note_key);
    assert(reader->page->placements[1].codepoint == 0x9898);
    assert(folio_reader_next(reader) && !folio_reader_image_key(reader));
    const glyph_placement_t* g = reader->page->placements;
    assert(g[3].codepoint == 0x1e && g[4].codepoint == 0x5c71 && g[5].codepoint == '[');
    assert(g[5].note_key && g[5].baseline == g[7].baseline && g[7].codepoint == ']');
    assert(!folio_reader_note_at(reader, g[3].x, g[3].baseline - 1));
    uint8_t frame = 0;
    folio_reader_draw(reader, &frame);
    assert(glyph_images == 2);
    assert(folio_reader_next(reader) && reader->page->title_index == 12);
    assert(reader->page->placement_count == 5 && reader->page->placements[0].codepoint == 0x6b63);
    assert(reader->page->placements[1].codepoint == 0x25a0);
    assert(folio_reader_next(reader) && !reader->page->title_index && reader->page->placement_count == 7);
    assert(folio_reader_next(reader) && !reader->page->title_index && reader->page->placements[2].note_key);
    assert(!folio_reader_next(reader));
    folio_reader_close(reader);
}

static bool mixed_info(const char* file, unsigned* w, unsigned* h, bool* transparent) {
    *transparent = false;
    bool chart = !strcmp(file, fixture_chart);
    *w = chart ? 1500 : 900;
    *h = chart ? 643 : 1200;
    return true;
}
static void test_weread_picture_flow(void) {
    const folio_weread_chapter_t toc[] = {{"a", "图文"}, {"b", "后记"}};
    const char* raw[] = {
        "<body><p>甲<img src='chart.png'/>乙</p><img src='photo.png'/><p>丙</p></body>",
        "<body><p>丁</p><img src='photo.png'/><p>戊</p></body>"
    };
    char error[192], path[256];
    folio_book_t book = {0};
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("flow", "图文测试", "", toc, 2, error, sizeof(error));
    assert(writer);
    for (size_t i = 0; i < 2; ++i)
        assert(folio_weread_cache_write_chapter(writer, i, (const uint8_t*)raw[i], strlen(raw[i]),
                                               FOLIO_WEREAD_XHTML, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, path, sizeof(path), error, sizeof(error)));
    assert(folio_weread_cache_export(path, book.path, sizeof(book.path), error, sizeof(error)));
    folio_reader_options_t options;
    folio_reader_options_default(&options);
    options.image_info = mixed_info;
    options.underline = 1;
    folio_reader_t* reader = folio_reader_open_with_options(&book, &font, &options);
    assert(reader && reader->page->image_count == 2 && reader->page->placement_count == 3);
    assert(reader->page->images[0].height == 96 && reader->page->images[1].height == 96);
    uint64_t missing_layout = reader->layout_hash;
    while (folio_reader_paginate_step(reader, 1)) {}
    assert(folio_reader_page_total(reader, false) == 2);
    uint32_t anchor = reader->page->placements[2].start;
    assert(folio_reader_toggle_bookmark(reader) && folio_reader_seek_anchor(reader, anchor));
    char key[17], tmp[256], layout[256];
    strcpy(key, folio_reader_image_key(reader));
    layout_path(reader, layout, sizeof(layout));
    assert(!access(layout, F_OK));
    folio_reader_close(reader);
    // A partial repair installs just one image and keeps the original EPUB.
    assert(write_fixture(book.path, "chart.png", key));
    assert(folio_wr_aux(book.path, FOLIO_WEREAD_IMAGE_PART, tmp, sizeof(tmp)));
    assert(!rename(fixture_chart, tmp) && folio_weread_install_image(writer, key));
    assert(access(layout, F_OK) && errno == ENOENT);
    reader = folio_reader_open_with_options(&book, &font, &options);
    assert(reader && folio_reader_pagination_pending(reader) && folio_reader_is_bookmarked(reader));
    assert(folio_reader_anchor(reader) == anchor && reader->page->image_count == 2);
    assert(reader->page->images[0].height < 96 && reader->page->images[1].height == 96);
    while (folio_reader_paginate_step(reader, 1)) {}
    folio_reader_close(reader);
    // An image-only repair regenerates the EPUB, not the progress identity.
    assert(folio_weread_cache_images(writer, 0, write_fixture, book.path));
    folio_weread_cache_close(writer);
    char refreshed[256];
    assert(folio_weread_cache_export(book.path, refreshed, sizeof(refreshed), error, sizeof(error)));
    assert(!strcmp(refreshed, book.path));
    reader = folio_reader_open_with_options(&book, &font, &options);
    assert(reader && reader->layout_hash != missing_layout && folio_reader_pagination_pending(reader));
    assert(folio_reader_anchor(reader) == anchor && folio_reader_is_bookmarked(reader));
    const page_layout_t* page = reader->page;
    assert(page->title_index == 1 && page->placement_count == 3 && page->line_count == 3);
    const folio_reader_image_t* a = folio_reader_image_at(reader, 0);
    const folio_reader_image_t* b = folio_reader_image_at(reader, 1);
    assert(a && b && strcmp(a->key, b->key) && !folio_reader_image_at(reader, 2));
    assert(a->height == a->width * 643 / 1500 && b->height > b->width);
    for (unsigned i = 0; i < 3; ++i) {
        const glyph_placement_t* g = &page->placements[i];
        int top = g->baseline - page->ascent;
        if (i) assert(top >= page->images[i-1].top + page->images[i-1].height);
        if (i < 2) assert(top + page->font_height < page->images[i].top);
        assert(top + page->font_height <= screen_height - BOTTOM_MARGIN);
        uint32_t start, end;
        assert(folio_reader_text_hit(reader, g->x, top + 1, &start, &end));
        assert(start == g->start && end == g->end);
        if (i < 2) assert(!folio_reader_text_hit(reader, screen_width/2, page->images[i].top + 1, &start, &end));
    }
    uint8_t frame = 0;
    folio_reader_draw(reader, &frame);
    assert(folio_reader_next(reader) && reader->page->image_count == 1 && reader->page->placement_count == 2);
    assert(folio_reader_previous(reader) && reader->page->image_count == 2);
    options.viewport_height = 330;
    options.viewport_width = 480;
    assert(folio_reader_set_options(reader, &options));
    while (folio_reader_paginate_step(reader, 1)) {}
    uint32_t total = folio_reader_page_total(reader, false);
    assert(total > 2 && folio_reader_jump_chapter(reader, 0));
    unsigned pages = 0, images = 0, glyphs = 0;
    do {
        page = reader->page;
        assert(page->end > page->start && page->placement_count + page->image_count > 0);
        ++pages;
        images += page->image_count;
        glyphs += page->placement_count;
        for (unsigned i = 0; i < page->image_count; ++i)
            assert(page->images[i].top + page->images[i].height <= options.viewport_height - BOTTOM_MARGIN);
    } while (folio_reader_next(reader));
    assert(total == pages && images == 3 && glyphs == 5 && !*folio_reader_error(reader));
    while (folio_reader_previous(reader)) --pages;
    assert(pages == 1 && folio_reader_is_bookmarked(reader));
    folio_reader_close(reader);
    puts("WeRead: mixed text, portrait and wide illustrations, repair reflow, hit tests and bookmarks passed");
}

static void test_weread_picture_edges(void) {
    const folio_weread_chapter_t toc[] = {{"a", "第二章 图"}, {"b", "图注"}};
    const char* raw[] = {
        "<body><h1>第二章 图</h1><img src='photo.png'/><p>下</p></body>",
        "<body><p>上<span data-wr-footernote='图注说明'/><img src='chart.png'/>下</p></body>"
    };
    char error[192];
    folio_book_t book = {0};
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("edges", "图注", "", toc, 2, error, sizeof(error));
    assert(writer);
    for (size_t i = 0; i < 2; ++i)
        assert(folio_weread_cache_write_chapter(writer, i, (const uint8_t*)raw[i], strlen(raw[i]),
                                               FOLIO_WEREAD_XHTML, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    for (size_t i = 0; i < 2; ++i) assert(folio_weread_cache_images(writer, i, write_fixture, book.path));
    folio_weread_cache_close(writer);
    folio_reader_options_t options;
    folio_reader_options_default(&options);
    options.image_info = mixed_info;
    options.viewport_height = 300;
    folio_reader_t* reader = folio_reader_open_with_options(&book, &font, &options);
    assert(reader && reader->page->title_index == 1 && reader->page->image_count == 1);
    const folio_reader_image_t* image = folio_reader_image_at(reader, 0);
    assert(image->top > TOP_MARGIN && image->height > image->width);
    assert(reader->page->placement_count == 1 && reader->page->placements[0].codepoint == 0x4e0b);
    assert(folio_reader_next(reader) && reader->page->image_count == 1);
    image = folio_reader_image_at(reader, 0);
    const glyph_placement_t* g = reader->page->placements;
    assert(reader->page->placement_count == 3 && g[0].codepoint == 0x4e0a && g[2].codepoint == 0x4e0b);
    assert(g[0].baseline < image->top && g[1].baseline > image->top + image->height);
    const char* note = folio_reader_note_at(reader, g[1].x, g[1].baseline - 1);
    char body[64];
    assert(note && folio_reader_note_text(reader, note, body, sizeof(body)) && !strcmp(body, "图注说明"));
    assert(!folio_reader_next(reader) && folio_reader_previous(reader) && reader->page->image_count == 1);
    folio_reader_close(reader);
}

static void test_weread_annotations(void) {
    const folio_weread_chapter_t toc[] = {{"n1","Notes"}, {"n2","Other"}};
    const char* raw =
        "<body><h1>A<a href='#q'>1</a></h1>"
        "<p>前<span class='reader_footer_note' data-wr-footernote='内联&amp;注释'></span>后"
        "<img src='icon.png' data-wr-footnote='图片脚注'/>文<a href='#r'>[2]</a>"
        "<a href='#x'><span data-wr-footernote='嵌套'>*</span></a>"
        "<a href='#y'><img src='icon.png' data-wr-footnote='嵌图'/></a>"
        "<a href='#z'>3</a><a href='#w'>4</a></p>"
        "<aside id='q'>标题注释</aside><p id='r'>第二<em>个</em>注释</p>"
        "<p><a name='z'></a>段落</p><p><a id='w' href='#back'>4</a>回链</p></body>";
    char error[128]; folio_book_t book = {0};
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("annotations", "Notes", "", toc, 2, error, sizeof(error));
    assert(writer);
    assert(folio_weread_cache_write_chapter(writer, 0, (const uint8_t*)raw, strlen(raw), FOLIO_WEREAD_XHTML, error, sizeof(error)));
    assert(folio_weread_cache_write_chapter(writer, 1, (const uint8_t*)"Text", 4, FOLIO_WEREAD_TEXT, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    folio_weread_cache_close(writer);
    folio_reader_t* reader = open_book(&book);
    const char* expected[] = {"标题注释", "内联&注释", "图片脚注", "第二个注释", "嵌套", "嵌图", "段落", "4回链"};
    size_t total = sizeof(expected) / sizeof(*expected);
    assert(reader->epub.note_count == total);
    while (folio_reader_paginate_step(reader, 2)) {}
    assert(!folio_reader_image_key(reader));
    uint64_t previous = 0;
    unsigned count = 0;
    for (unsigned row = 0; row < reader->page->line_count; ++row) {
        const line_layout_t* line = &reader->page->lines[row];
        for (unsigned i = 0; i < line->count; ++i) {
            const glyph_placement_t* glyph = &reader->page->placements[line->first + i];
            if (!glyph->note_key || glyph->note_key == previous) continue;
            int x = line_glyph_x(reader, line, i);
            if (!count) assert(line->heading && x > glyph->x + 20);
            font.height = 56; // The footer uses different metrics from the body.
            const char* key = folio_reader_note_at(reader, x + 4, glyph->baseline - 5);
            font.height = 20;
            char text[96];
            assert(key && folio_reader_note_text(reader, key, text, sizeof(text)));
            assert(count < total && !strcmp(text, expected[count]));
            previous = glyph->note_key; ++count;
        }
    }
    assert(count == total && !folio_reader_note_at(reader, 2, 2));
    assert(folio_reader_position(reader) == 0);
    assert(folio_reader_next(reader) && !folio_reader_note_at(reader, 2, 2));
    assert(folio_reader_previous(reader) && reader->epub.note_count == total);
    folio_reader_close(reader);
}
static void test_weread_reader(void) {
    const folio_weread_chapter_t chapters[] = {{"chapter1", "云端第一章"}, {"chapter2", "云端第二章"}};
    char error[256]; folio_book_t book = {0};
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("reader", "云端书名", "作者", chapters, 2, error, sizeof(error));
    assert(writer);
    char raw[8500];
    strcpy(raw, "<body><p>来自微信读书的中文正文&amp;Emoji😀</p><p>");
    size_t prefix = strlen(raw); memset(raw + prefix, 'a', 8000);
    strcpy(raw + prefix + 8000, "</p></body>");
    assert(folio_weread_cache_write_chapter(writer, 0, (const uint8_t*)raw, strlen(raw), FOLIO_WEREAD_XHTML, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    folio_weread_cache_close(writer);
    snprintf(book.title, sizeof(book.title), "scan fallback");
    folio_reader_t* reader = open_book(&book);
    assert(!strcmp(folio_reader_title(reader), "云端书名"));
    assert(folio_reader_chapter_count(reader) == 1);
    assert(reader->page->placements[0].codepoint == 0x6765);
    assert(folio_reader_seek(reader, 5000)); assert(folio_reader_toggle_bookmark(reader));
    uint32_t saved_position = folio_reader_position(reader); assert(saved_position > 0);
    folio_reader_close(reader);
    char exported[256];assert(folio_weread_cache_export(book.path,exported,sizeof(exported),error,sizeof(error)));
    snprintf(book.path,sizeof(book.path),"%s",exported);
    reader = open_book(&book); assert(folio_reader_position(reader) == saved_position); assert(folio_reader_bookmark_count(reader) == 1);
    folio_reader_close(reader);
    writer = folio_weread_cache_begin("reader", "云端书名", "作者", chapters, 2, error, sizeof(error)); assert(writer);
    assert(folio_weread_cache_write_chapter(writer, 1, (const uint8_t*)"第二章正文", strlen("第二章正文"), FOLIO_WEREAD_TEXT, error, sizeof(error)));
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    folio_weread_cache_close(writer);
    assert(folio_weread_cache_export(book.path,exported,sizeof(exported),error,sizeof(error)));
    snprintf(book.path,sizeof(book.path),"%s",exported);
    reader = open_book(&book); assert(folio_reader_position(reader) == 0); assert(folio_reader_bookmark_count(reader) == 0);
    assert(folio_reader_chapter_count(reader) == 2); assert(folio_reader_jump_chapter(reader, 1)); folio_reader_close(reader);
    const char portable[] = BOOK_DIR "/独立副本 [wr-61].epub";
    FILE* file = fopen(portable, "wb"); assert(file && !fclose(file));
    folio_book_t found[128]; size_t count = folio_library_scan(found, 128);
    bool matched = false, fallback = false;
    for (size_t i = 0; i < count; ++i) {
        if (!strcmp(found[i].path, book.path)) { matched = true; assert(!strcmp(found[i].title, "云端书名")); }
        if (!strcmp(found[i].path, portable)) { fallback = true; assert(!strcmp(found[i].title, "独立副本 [wr-61]")); }
    }
    assert(matched && fallback);
}
static void test_empty_frontmatter_boundary(void) {
    const folio_weread_chapter_t chapters[] = {
        {"cover", "封面"}, {"blank", "扉页"}, {"copyright", "版权信息"}, {"body", "第一章"}
    };
    const char* contents[] = {"\n\n", " \n", "版权信息\n作者：测试作者\n版权所有。", "\n 第一章\n正文内容。"};
    char error[256]; folio_book_t book = {0};
    folio_weread_cache_writer_t* writer = folio_weread_cache_begin("frontmatter", "版权页分页测试", "作者",
        chapters, 4, error, sizeof(error));
    assert(writer);
    for (size_t i = 0; i < 4; ++i) {
        assert(folio_weread_cache_write_chapter(writer, i, (const uint8_t*)contents[i], strlen(contents[i]),
            FOLIO_WEREAD_TEXT, error, sizeof(error)));
    }
    assert(folio_weread_cache_publish(writer, book.path, sizeof(book.path), error, sizeof(error)));
    folio_weread_cache_close(writer);
    folio_reader_t* reader = open_book(&book);
    uint32_t copyright_start = reader->epub.chapters[2].offset;
    assert(reader->page->placement_count == 16); // The whole copyright block, never just “版”.
    assert(reader->page->placements[0].codepoint == 0x7248);
    assert(folio_reader_position(reader) == copyright_start);
    assert(folio_reader_current_chapter(reader) == 2);
    assert(folio_reader_chapter_page_number(reader) == 1);
    while (folio_reader_paginate_step(reader, 3)) {}
    assert(folio_reader_page_total(reader, false) == 2);
    assert(folio_reader_page_total(reader, true) == 1);
    assert(folio_reader_next(reader));
    assert(folio_reader_current_chapter(reader) == 3);
    // The numbered chapter opener replaces its duplicate source heading.
    assert(reader->page->title_index == 4);
    assert(!reader->page->lines[0].heading);
    assert(reader->page->placements[0].codepoint == 0x6b63); // 正
    assert(reader->page->placements[0].baseline > TOP_MARGIN + folio_font_line_height(reader->font));
    assert(folio_reader_page_number(reader) == 2);
    assert(folio_reader_chapter_page_number(reader) == 1);
    assert(!folio_reader_next(reader));
    assert(folio_reader_previous(reader));
    assert(folio_reader_position(reader) == copyright_start);
    assert(folio_reader_jump_chapter(reader, 0)); // Empty cover resolves to first readable chapter.
    assert(folio_reader_current_chapter(reader) == 2);
    assert(folio_reader_toggle_bookmark(reader));
    // A pre-fix saved position/bookmark on the empty cover must still load.
    char progress_path[sizeof(reader->progress_path) + 4];
    snprintf(progress_path, sizeof(progress_path), "%s.%d", reader->progress_path, reader->active_slot);
    FILE* saved = fopen(progress_path, "r+b"); assert(saved);
    progress_record_t record;
    assert(fread(&record, 1, sizeof(record), saved) == sizeof(record));
    record.offset = record.bookmarks[0].offset = 0;
    record.checksum = checksum_bytes(&record, offsetof(progress_record_t, checksum));
    rewind(saved); assert(fwrite(&record, 1, sizeof(record), saved) == sizeof(record));
    assert(fclose(saved) == 0);
    folio_reader_close(reader);
    reader = open_book(&book);
    assert(folio_reader_bookmark_count(reader) == 1);
    assert(folio_reader_jump_bookmark(reader, 0));
    assert(folio_reader_current_chapter(reader) == 2);
    assert(reader->page->placement_count == 16);
    folio_reader_close(reader);
}
static void check_chapter_labels(const char* const* titles, const char* const* expected, size_t count) {
    folio_reader_t* reader = reader_alloc(sizeof(*reader)); assert(reader);
    reader->is_epub = true;
    reader->epub.chapter_count = count;
    reader->epub.chapters = calloc(count, sizeof(*reader->epub.chapters)); assert(reader->epub.chapters);
    for (size_t i = 0; i < count; ++i) {
        snprintf(reader->epub.chapters[i].title, FOLIO_EPUB_TITLE_CAP, "%s", titles[i]);
        reader->epub.chapters[i].offset = (uint32_t)(i * 100);
    }
    char label[160];
    for (size_t i = 0; i < count; ++i) {
        folio_reader_chapter_label(reader, i, label, sizeof(label));
        assert(!strcmp(label, expected ? expected[i] : titles[i]));
        assert(!strcmp(folio_reader_chapter_title(reader, i), titles[i]));
        assert(reader->epub.chapters[i].offset == i * 100);
    }
    folio_reader_chapter_label(reader, count, label, sizeof(label)); assert(!*label);
    folio_reader_chapter_label(NULL, 0, label, sizeof(label)); assert(!*label);
    folio_reader_chapter_label(reader, 0, NULL, 0);
    folio_epub_free(&reader->epub); free(reader);
}
static void test_chapter_display_context(void) {
    const char* titles[] = {"封面", "版权信息", "一 开车", "2", "3", "二 疯子", "2", "3", "4",
                           "三 弃婴", "2", "3", "4", "5"};
    const char* labels[] = {"封面", "版权信息", "一 开车", "一 开车 · 2", "一 开车 · 3", "二 疯子",
                           "二 疯子 · 2", "二 疯子 · 3", "二 疯子 · 4", "三 弃婴", "三 弃婴 · 2",
                           "三 弃婴 · 3", "三 弃婴 · 4", "三 弃婴 · 5"};
    check_chapter_labels(titles, labels, sizeof(titles) / sizeof(titles[0]));
    const char* from_one[] = {"十一　三个人", "1", "2", "十二 又一天", "1", "2"};
    const char* from_one_labels[] = {"十一　三个人", "十一　三个人 · 1", "十一　三个人 · 2",
                                    "十二 又一天", "十二 又一天 · 1", "十二 又一天 · 2"};
    check_chapter_labels(from_one, from_one_labels, 6);
    const char* wencheng[] = {"封面", "版权信息", "一", "二", "三", "四"};
    check_chapter_labels(wencheng, NULL, 6);
    const char* bare[] = {"封面", "序言", "1", "2", "3"};
    check_chapter_labels(bare, NULL, 5);
    const char* broken[] = {"一 开车", "2", "3", "5", "二 疯子", "2"};
    check_chapter_labels(broken, NULL, 6); // Validate the entire run, not merely its prefix.
    const char* restart[] = {"一 开车", "2", "3", "1", "2"};
    check_chapter_labels(restart, NULL, 5);
    const char* unfamiliar[] = {"Chapter One", "1", "2", "一二 标题", "1", "2", "一 2", "1", "2",
                                "一 二", "1", "2", "一 开车", "01", "02", "二 疯子", "3", "4"};
    check_chapter_labels(unfamiliar, NULL, sizeof(unfamiliar) / sizeof(unfamiliar[0]));
    const char* interrupted[] = {"一 开车", "1", "版权信息", "2", "3"};
    check_chapter_labels(interrupted, NULL, 5);

    folio_reader_t* reader = reader_alloc(sizeof(*reader)); assert(reader);
    reader->is_epub = true; reader->epub.chapter_count = 3;
    reader->epub.chapters = calloc(3, sizeof(*reader->epub.chapters)); assert(reader->epub.chapters);
    strcpy(reader->epub.chapters[0].title, "一 ");
    for (size_t i = 0; i < 30; ++i) strcat(reader->epub.chapters[0].title, "长");
    strcpy(reader->epub.chapters[1].title, "2"); strcpy(reader->epub.chapters[2].title, "3");
    char full[160]; folio_reader_chapter_label(reader, 1, full, sizeof(full));
    assert(strstr(full, " · 2"));
    for (size_t cap = 0; cap <= sizeof(full); ++cap) {
        char small[161]; memset(small, 0x5A, sizeof(small));
        folio_reader_chapter_label(reader, 1, small, cap);
        assert((unsigned char)small[cap] == 0x5A);
        if (!cap) continue;
        assert(strlen(small) < cap);
        const char* cursor = small;
        while (*cursor) assert(folio_utf8_next(&cursor) != 0xFFFD);
        if (cap >= 16) assert(!strcmp(small + strlen(small) - strlen(" · 2"), " · 2"));
    }
    folio_epub_free(&reader->epub); free(reader);
}
static folio_book_t mobi_file(const char* name) {
    folio_book_t b = {.title = "MOBI"};
    snprintf(b.path, sizeof(b.path), BOOK_DIR "/%s", name);
    return b;
}

static void test_mobi(void) {
    folio_book_t books[32];
    size_t count = folio_library_scan(books, 32);
    folio_book_t book = mobi_file("Chinese.MoBi");
    size_t i = 0;
    while (i < count && strcmp(books[i].path, book.path)) ++i;
    assert(i < count);
    char title[128], author[128];
    assert(folio_mobi_metadata(book.path, title, sizeof(title), author, sizeof(author)));
    assert(!strcmp(title, "山川笔记") && !strcmp(author, "林舟"));
    assert(folio_mobi_metadata(book.path, title, 6, author, 3));
    assert(!strcmp(title, "山") && !*author);
    folio_reader_t* r = open_book(&books[i]);
    assert(!strcmp(folio_reader_title(r), "山川笔记") && !strcmp(folio_reader_encoding(r), "MOBI"));
    assert(folio_reader_chapter_count(r) == 2);
    assert(!strcmp(r->epub.chapters[1].title, "第二章 远山"));
    char line[128];
    rewind(r->file);
    assert(fgets(line, sizeof(line), r->file) && !strcmp(line, "第一章 山路\n"));
    assert(fgets(line, sizeof(line), r->file) && !strcmp(line, "雪&风。\n"));
    assert(folio_reader_jump_chapter(r, 1) && folio_reader_next(r));
    assert(folio_reader_toggle_bookmark(r) && folio_reader_save(r));
    uint32_t position = folio_reader_position(r);
    char cache[256];
    snprintf(cache, sizeof(cache), "%s", r->epub.text_path);
    folio_reader_close(r);
    for (int reopen = 0; reopen < 2; ++reopen) {
        if (reopen) assert(!unlink(cache));
        r = open_book(&book);
        assert(folio_reader_position(r) == position && folio_reader_current_chapter(r) == 1);
        assert(folio_reader_bookmark_count(r) == 1 && folio_reader_bookmark_position(r, 0) == position);
        folio_reader_close(r);
    }
    book = mobi_file("sections.mobi");
    r = open_book(&book);
    assert(folio_reader_chapter_count(r) == 2 && r->epub.chapters[0].offset > 0);
    assert(!strcmp(r->epub.chapters[0].title, "第一節 風"));
    folio_reader_close(r);
    const char* names[] = {"packed.mobi", "dictionary.mobi", "western.mobi"};
    const char* lines[] = {"abcabc A\n", "abcabc\n", "“café”\n"};
    for (i = 0; i < 3; ++i) {
        book = mobi_file(names[i]);
        r = open_book(&book);
        rewind(r->file);
        assert(fgets(line, sizeof(line), r->file) && !strcmp(line, lines[i]));
        folio_reader_close(r);
    }
    book = mobi_file("image.mobi");
    r = open_book(&book);
    assert(folio_reader_next(r));
    const char* key = folio_reader_image_key(r);
    assert(key && !strcmp(key, "0000000000000001"));
    size_t cover_size, image_size;
    uint8_t* cover = folio_mobi_image(book.path, NULL, &cover_size);
    uint8_t* image = folio_mobi_image(book.path, key, &image_size);
    assert(cover && image && image_size == cover_size && !memcmp(cover, image, image_size));
    free(image); free(cover);
    assert(!folio_mobi_image(book.path, "ffffffffffffffff", &image_size));
    folio_reader_close(r);
    const char* broken[] = {"encrypted", "kf8", "distance", "trailing", "cycle", "short", "truncated", "offset"};
    for (i = 0; i < sizeof(broken) / sizeof(*broken); ++i) {
        snprintf(book.path, sizeof(book.path), BOOK_DIR "/%s.mobi", broken[i]);
        assert(!folio_reader_open(&book, &font) && *folio_reader_last_error());
        if (!i) assert(strstr(folio_reader_last_error(), "加密"));
        if (i == 1) assert(strstr(folio_reader_last_error(), "KF8"));
    }
    puts("MOBI: shelf, metadata, UTF-8, CP1252, PalmDOC, HUFF/CDIC, images, progress, TOC and damaged files passed");
}
int main(void) {
    assert(ensure_directory(FOLIO_SD_ROOT));
    assert(ensure_directory(BOOK_DIR));
    test_mobi();
    folio_book_t book = {.title="Reflow", .path=BOOK_DIR "/Reflow.PDF"};
    folio_reader_t *pdf = open_book(&book);
    assert(!strcmp(folio_reader_encoding(pdf),"PDF"));
    assert(fseek(pdf->file,0,SEEK_SET)==0);
    char line[64];
    assert(fgets(line,sizeof(line),pdf->file) && !strcmp(line,"Folio PDF reader\n"));
    assert(fgets(line,sizeof(line),pdf->file) && !strcmp(line,"中文\n"));
    assert(folio_reader_next(pdf));
    uint32_t position = folio_reader_position(pdf);
    folio_reader_close(pdf);
    pdf=open_book(&book);
    assert(folio_reader_position(pdf)==position);
    folio_reader_close(pdf);
    snprintf(book.path,sizeof(book.path),BOOK_DIR "/NoText.pdf");
    assert(!folio_reader_open(&book,&font));
    snprintf(book.path,sizeof(book.path),BOOK_DIR "/Scan.pdf");
    pdf = open_book(&book);
    uint32_t unknown; assert(!folio_reader_word_count(pdf,&unknown));
    assert(pdf->scan.count == 2 && pdf->scan.pixels && !pdf->file);
    assert(!folio_reader_pagination_pending(pdf) && !folio_reader_pagination_pending(NULL));
    assert(folio_reader_next(pdf) && !folio_reader_next(pdf));
    folio_reader_options_t wide=pdf->options;
    wide.viewport_width=screen_height;wide.viewport_height=screen_width;
    assert(folio_reader_set_options(pdf,&wide) && pdf->scan.pixels && pdf->page->number==1);
    assert(pdf->scan.width<=wide.viewport_width && pdf->scan.height<=(unsigned)wide.viewport_height-BOTTOM_MARGIN);
    folio_reader_close(pdf);
    pdf = open_book(&book);
    assert(pdf->page->number == 1 && folio_reader_previous(pdf) && pdf->page->number == 0);
    folio_reader_close(pdf);
    test_continuation_and_eof();
    test_uniform_paragraph_indent();
    test_indent_cache_upgrade();
    test_weread_paragraph_indent();
    test_restart_and_previous();
    test_torn_slot();
    test_layout_key_uses_body_font();
    test_unreadable_progress_slot();
    test_picture_cache_upgrade();
    test_large_toc();
    test_failed_read_preserves_page();
    test_save_failure_and_bookmark_limit();
    test_bom_gbk_and_punctuation();
    test_reflow_seek_epub();
    test_weread_reader();
    test_opening_decoration_and_media();
    test_weread_picture_flow();
    test_weread_picture_edges();
    test_weread_annotations();
    test_note_reflow();
    test_empty_frontmatter_boundary();
    test_chapter_display_context();
    puts("reader: pagination, restart/backtracking, torn slots, source replacement, I/O rollback, encoding, punctuation, reflow, EPUB integration passed");
    return 0;
}
