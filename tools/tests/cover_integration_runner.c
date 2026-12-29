#include "folio_cover.h"
#include "folio_epub.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCREEN_W 684
#define SCREEN_H 1216
static uint8_t framebuffer[SCREEN_W * SCREEN_H];
static bool landscape;
static bool check_memory;
static bool deny_canvas;
static unsigned cancel_after;
static EpdRect rect = {40, 50, 192, 288};

bool folio_io_cancelled(void) { return cancel_after && --cancel_after == 0; }

void* heap_caps_malloc(size_t size, unsigned caps) {
    (void)caps;
    if (check_memory) assert(size <= 420u * 1024u);
    if (deny_canvas && size >= 300u * 1024u) return NULL;
    return malloc(size);
}
int epd_rotated_display_width(void) { return landscape ? SCREEN_H : SCREEN_W; }
int epd_rotated_display_height(void) { return landscape ? SCREEN_W : SCREEN_H; }
void epd_draw_pixel(int x, int y, uint8_t gray, uint8_t* target) {
    assert(x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height);
    assert(gray % 17 == 0);
    target[(size_t)y * epd_rotated_display_width() + x] = gray;
}

static uint32_t draw(const char* path, bool expected) {
    memset(framebuffer, 42, sizeof(framebuffer));
    assert(folio_cover_draw(path, framebuffer, rect) == expected);
    size_t nonwhite = 0;
    uint32_t hash = UINT32_C(2166136261);
    for (int y = 0; y < SCREEN_H; ++y) for (int x = 0; x < SCREEN_W; ++x) {
        uint8_t gray = framebuffer[(size_t)y * SCREEN_W + x];
        bool inside = x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
        if (!expected || !inside) { assert(gray == 42); continue; }
        assert(gray % 17 == 0);
        nonwhite += gray < 255;
        hash = (hash ^ gray) * UINT32_C(16777619);
    }
    if (expected) assert(nonwhite > 128);
    return hash;
}

static void picture_key(const char* path, char key[17]) {
    if (strstr(path, ".mobi")) {
        strcpy(key, "0000000000000001");
        return;
    }
    folio_epub_t book = {0};
    char error[192];
    assert(folio_epub_prepare(path, &book, error, sizeof(error)));
    FILE* text = fopen(book.text_path, "rb");
    assert(text);
    char data[256] = {0};
    assert(fread(data, 1, sizeof(data) - 1, text) > 0);
    assert(!fclose(text));
    assert(book.picture_count == 1);
    const folio_picture_span_t* picture = book.pictures;
    assert(picture->start == 6 && picture->end < strlen(data));
    assert(!strncmp(data + picture->start, "[图片]", strlen("[图片]")));
    assert(!strcmp(data + picture->end, "\nEnd\n"));
    snprintf(key, 17, "%016llx", (unsigned long long)picture->key);
    folio_epub_free(&book);
}

static void picture(const char* path, bool wide, bool expected, bool check_pixels) {
    char key[17];
    picture_key(path, key);
    landscape = wide;
    rect = landscape ? (EpdRect){20, 48, 1176, 564} : (EpdRect){40, 48, 604, 1096};
    memset(framebuffer, 42, sizeof(framebuffer));
    bool drawn = folio_cover_draw_illustration(path, key, framebuffer, rect);
    if (drawn != expected) fprintf(stderr, "Image %s drawn=%d expected=%d\n", path, drawn, expected);
    assert(drawn == expected);
    int width = epd_rotated_display_width(), height = epd_rotated_display_height();
    unsigned ink = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        uint8_t pixel = framebuffer[y * width + x];
        if (!expected || x < rect.x || y < rect.y || x >= rect.x + rect.width || y >= rect.y + rect.height)
            assert(pixel == 42);
        else {
            assert(pixel % 17 == 0);
            if (pixel < 255) ++ink;
        }
    }
    if (expected) assert(ink > 10000);
    if (expected && check_pixels) {
        assert(framebuffer[rect.y * width + rect.x] == 255);
        if (strstr(path, "png") || strstr(path, "compressed.epub")) {
            int center = (rect.y + rect.height / 2) * width + rect.x + rect.width / 2;
            assert(framebuffer[center - 120] < 64 && framebuffer[center + 120] > 192);
        }
    }
}

int main(int argc, char** argv) {
    if (argc == 11 && !strcmp(argv[1], "--pictures")) {
        check_memory = true;
        for (int i = 2; i < argc; ++i) picture(argv[i], i & 1, i <= 6, true);
        deny_canvas = true;
        picture(argv[2], false, false, false);
        deny_canvas = false;
        cancel_after = 800;
        picture(argv[3], true, false, false);
        assert(!cancel_after);
        picture(argv[3], true, true, true);
        picture(argv[2], true, true, true);
        puts("streamed 3 MiB+ JPEG and PNG passed: EPUB stored/deflated, MOBI, portrait/landscape, bad CRC and truncation");
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "--additional")) {
        check_memory = true;
        for (int i = 2; i < argc; ++i) picture(argv[i], i & 1, true, false);
        return 0;
    }
    assert(argc == 6);
    uint32_t hashes[3];
    for (int i = 0; i < 3; ++i) hashes[i] = draw(argv[i + 1], true);
    assert(hashes[0] != hashes[1] && hashes[1] != hashes[2] && hashes[0] != hashes[2]);
    (void)draw(argv[4], false);
    (void)draw(argv[5], false);
    // Revisit in a different order to catch accidental cross-book cache reuse.
    for (int i = 2; i >= 0; --i) assert(draw(argv[i + 1], true) == hashes[i]);
    folio_cover_clear_cache();
    for (int i = 0; i < 3; ++i) assert(draw(argv[i + 1], true) == hashes[i]);
    folio_cover_clear_cache();
    puts("real EPUB -> cover image -> decoder -> framebuffer passed: EPUB3 PNG, EPUB2 JPEG, guide SVG; corrupt/missing rejected; cache identity and bounds checked");
    return 0;
}
