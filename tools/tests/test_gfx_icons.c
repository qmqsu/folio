#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "folio_gfx.h"

#define WIDTH 684
#define HEIGHT (16 + 96 * ((FOLIO_ICON_COUNT + 3) / 4))
static uint8_t screen[WIDTH * HEIGHT];
static const int sizes[] = {8, 12, 16, 20, 24, 25, 26, 28, 30, 32, 36, 42, 44, 48, 64, 65, 72, 80, 96, 112, 128, 256};
static unsigned outside, writes;
int epd_rotated_display_width(void) { return WIDTH; }
int epd_rotated_display_height(void) { return HEIGHT; }
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* fb) {
    if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT) { ++outside; return; }
    // Only the high nibble reaches the panel. Expand it for the PGM preview.
    fb[(size_t)y * WIDTH + x] = (uint8_t)((color >> 4) * 17);
    ++writes;
}
void epd_fill_rect(EpdRect rect, uint8_t color, uint8_t* fb) {
    for (int y = rect.y; y < rect.y + rect.height; ++y)
        for (int x = rect.x; x < rect.x + rect.width; ++x) epd_draw_pixel(x, y, color, fb);
}
void epd_draw_rect(EpdRect r, uint8_t color, uint8_t* fb) {
    epd_fill_rect((EpdRect){r.x,r.y,r.width,1},color,fb);
    epd_fill_rect((EpdRect){r.x,r.y+r.height-1,r.width,1},color,fb);
    epd_fill_rect((EpdRect){r.x,r.y,1,r.height},color,fb);
    epd_fill_rect((EpdRect){r.x+r.width-1,r.y,1,r.height},color,fb);
}

static void check_axis_lines(void) {
    // Compare to the original square brush, including its bias at even widths.
    static uint8_t expected[sizeof(screen)];
    for (int thickness = 1; thickness <= 16; ++thickness) {
        for (int vertical = 0; vertical < 2; ++vertical) {
            memset(screen, 255, sizeof(screen));
            memset(expected, 255, sizeof(expected));
            unsigned painted = 0;
            for (int p = -10; p <= 55; ++p)
                for (int a = 0; a < thickness; ++a)
                    for (int b = 0; b < thickness; ++b) {
                        int x = (vertical ? 11 : p) + a - thickness / 2;
                        int y = (vertical ? p : 11) + b - thickness / 2;
                        if (x < 0 || y < 0) continue;
                        if (expected[y * WIDTH + x]) ++painted;
                        expected[y * WIDTH + x] = 0;
                    }
            writes = 0;
            if (vertical) folio_gfx_line(screen, 11, -10, 11, 55, 0, thickness);
            else folio_gfx_line(screen, 55, 11, -10, 11, 0, thickness);
            assert(writes == painted);
            assert(memcmp(screen, expected, sizeof(screen)) == 0);
        }
    }
}

// Compare a square on white with the same glyph in wide and tall containers.
// A fourth copy has a sentinel background to catch white fills in empty space.
static void check_icon(folio_icon_t kind, int side) {
    const int stride = side + 24;
    const int below = stride * WIDTH;
    const int pad = side + 16 <= 256 ? 8 : 0; // API limit includes the padding.
    const uint8_t sentinel = 0x7b; // Never produced by the panel's 16 shades.
    assert(2 * stride <= WIDTH && 2 * stride <= HEIGHT);
    memset(screen, 255, sizeof(screen));
    for (int y = 0; y < side; ++y)
        memset(screen + (stride + 12 + y) * WIDTH + stride + 12, sentinel, side);
    folio_gfx_icon(screen, (EpdRect){12, 12, side, side}, kind, 0);
    folio_gfx_icon(screen, (EpdRect){stride + 12 - pad, 12, side + 2*pad, side}, kind, 0x40);
    folio_gfx_icon(screen, (EpdRect){12, stride + 12 - pad, side, side + 2*pad}, kind, 0xa0);
    folio_gfx_icon(screen, (EpdRect){stride + 12, stride + 12, side, side}, kind, 0);

    int painted = 0, transitions = 0, darkest = 255;
    for (int y = 0; y < side; ++y) {
        uint8_t* row = screen + (12 + y) * WIDTH + 12;
        for (int x = 0; x < side; ++x) {
            uint8_t ink = row[x], muted = row[stride+x], disabled = row[below+x];
            assert(ink <= muted && muted <= disabled);
            assert(muted >= 0x44 && disabled >= 0xaa);
            if (ink == 255) {
                assert(row[below+stride+x] == sentinel);
                continue;
            }
            assert(row[below+stride+x] != sentinel);
            if (side >= 24) assert(x && y && x+1 < side && y+1 < side);
            if (ink < darkest) darkest = ink;
            if (ink > 0) ++transitions;
            if (ink <= 0x88) assert(ink < muted && muted < disabled && disabled < 255);
            if (ink == 0) assert(muted == 0x44 && disabled == 0xaa);
            ++painted;
        }
        // Erase only the four allowed squares. Any remaining ink escaped.
        memset(row, 255, side);
        memset(row + stride, 255, side);
        memset(row + below, 255, side);
        memset(row + below + stride, 255, side);
    }
    assert(painted > 0 && painted < side * side);
    if (side >= 24) assert(darkest <= 0x88);
    if (side >= 24 && kind == FOLIO_ICON_CHEVRON_RIGHT) assert(transitions > 0);
    for (size_t i = 0; i < sizeof(screen); ++i) assert(screen[i] == 255);
}

static void check_chevrons(int side) {
    memset(screen, 255, sizeof(screen));
    folio_gfx_icon(screen, (EpdRect){0, 0, side, side}, FOLIO_ICON_CHEVRON_LEFT, 0);
    folio_gfx_icon(screen, (EpdRect){side, 0, side, side}, FOLIO_ICON_CHEVRON_RIGHT, 0);
    bool distinct = false;
    for (int y = 0; y < side; ++y) {
        const uint8_t* row = screen + y * WIDTH;
        for (int x = 0; x < side; ++x) {
            assert(row[x] == row[2 * side - 1 - x]);
            if (row[x] != row[side + x]) distinct = true;
        }
    }
    assert(distinct);
}

static void check_clipping(void) {
    // A clipped icon retains the corresponding part of the original artwork.
    memset(screen, 255, sizeof(screen));
    folio_gfx_icon(screen, (EpdRect){64, 64, 48, 48}, FOLIO_ICON_POWER, 0);
    folio_gfx_icon(screen, (EpdRect){-20, -20, 48, 48}, FOLIO_ICON_POWER, 0);
    folio_gfx_icon(screen, (EpdRect){WIDTH-20, HEIGHT-20, 48, 48}, FOLIO_ICON_POWER, 0);
    for (int y = 0; y < 28; ++y)
        assert(!memcmp(screen + y * WIDTH, screen + (84 + y) * WIDTH + 84, 28));
    for (int y = 0; y < 20; ++y)
        assert(!memcmp(screen + (HEIGHT-20+y) * WIDTH + WIDTH-20, screen + (64+y) * WIDTH + 64, 20));
}

static void check_tinted_cover(void) {
    memset(screen, 0xee, sizeof(screen));
    folio_gfx_icon_on(screen, (EpdRect){0, 0, 65, 65}, FOLIO_ICON_BOOK, 0x60, 0xe0);
    unsigned core = 0, edge = 0;
    for (int y = 0; y < 65; ++y) for (int x = 0; x < 65; ++x) {
        uint8_t pixel = screen[y * WIDTH + x];
        assert(pixel >= 0x66 && pixel <= 0xee);
        if (pixel == 0x66) ++core;
        else if (pixel != 0xee) ++edge;
    }
    assert(core && edge);
}

int main(int argc, char** argv) {
    const size_t size_count = sizeof(sizes) / sizeof(sizes[0]);
    for (size_t i = 0; i < size_count; ++i) {
        for (int icon = 0; icon < FOLIO_ICON_COUNT; ++icon) check_icon((folio_icon_t)icon, sizes[i]);
        check_chevrons(sizes[i]);
    }
    check_clipping();
    check_tinted_cover();
    folio_gfx_line(screen, -30, -30, 30, 30, 0, 4);
    folio_gfx_line(screen, WIDTH+20, HEIGHT+20, WIDTH-30, HEIGHT-30, 0, 3);
    folio_gfx_circle(screen, 0, 0, 30, 0, 3);
    folio_gfx_circle(screen, WIDTH-1, HEIGHT-1, 30, 0, 3);
    check_axis_lines();
    folio_gfx_text(screen, INT_MAX, 0, 8, "Aa", 0);
    folio_gfx_text(screen, 0, INT_MAX, 8, "A\na", 0);
    folio_gfx_text(screen, -5, -5, 2, "A\na", 0);
    folio_gfx_rule(screen, INT_MAX, 1, INT_MAX, 0);
    folio_gfx_outline(screen, (EpdRect){4, 1, INT_MAX, INT_MAX}, 0);
    assert(outside == 0);

    // Case-sensitive Wi-Fi passwords and session URLs must remain readable
    // before a Chinese TTF has been installed.
    for(char letter='a';letter<='z';++letter) {
        uint8_t lower[35],upper[35];char value[2]={letter,0};
        memset(screen,255,sizeof(screen));folio_gfx_text(screen,20,20,1,value,0);
        for(int y=0;y<7;++y)for(int x=0;x<5;++x)lower[y*5+x]=screen[(20+y)*WIDTH+20+x];
        value[0]=(char)(letter-'a'+'A');memset(screen,255,sizeof(screen));folio_gfx_text(screen,20,20,1,value,0);
        for(int y=0;y<7;++y)for(int x=0;x<5;++x)upper[y*5+x]=screen[(20+y)*WIDTH+20+x];
        assert(memcmp(lower,upper,sizeof(lower))!=0);
    }

    if (argc == 2) {
        // Designated entries keep the sheet aligned when the enum changes.
        #define ICON_LABEL(name) [FOLIO_ICON_##name] = #name
        static const char* const labels[FOLIO_ICON_COUNT] = {
            ICON_LABEL(BACK), [FOLIO_ICON_CHEVRON_LEFT]="CHEVRON LEFT", [FOLIO_ICON_CHEVRON_RIGHT]="CHEVRON RIGHT",
            ICON_LABEL(GRID), ICON_LABEL(LIST), ICON_LABEL(BOOK), ICON_LABEL(BOOKMARK), ICON_LABEL(TYPE),
            ICON_LABEL(SETTINGS), ICON_LABEL(REFRESH), ICON_LABEL(POWER), ICON_LABEL(LOCK), ICON_LABEL(CHECK),
            ICON_LABEL(PLUS), ICON_LABEL(MINUS), ICON_LABEL(CLOSE), ICON_LABEL(HOME), [FOLIO_ICON_WIFI]="WI-FI",
            ICON_LABEL(SYNC), [FOLIO_ICON_BOOKMARK_ADD]="BOOKMARK ADD", [FOLIO_ICON_BOOKMARK_REMOVE]="BOOKMARK REMOVE",
            ICON_LABEL(SEARCH), ICON_LABEL(FOLDER), ICON_LABEL(FILE), ICON_LABEL(TRASH), ICON_LABEL(WARNING),
            ICON_LABEL(IMAGE), ICON_LABEL(ACCOUNT), ICON_LABEL(DISPLAY), ICON_LABEL(LAYOUT), ICON_LABEL(SHELF),
            ICON_LABEL(HOURGLASS),
        };
        #undef ICON_LABEL
        memset(screen, 255, sizeof(screen));
        for (int i = 0; i < FOLIO_ICON_COUNT; ++i) {
            int x = 16 + (i % 4) * 164, y = 12 + (i / 4) * 96;
            char fallback[24];
            snprintf(fallback, sizeof(fallback), "ICON %d", i);
            const char* label = labels[i] ? labels[i] : fallback;
            folio_gfx_icon(screen, (EpdRect){x+54,y,48,48}, (folio_icon_t)i, 0);
            folio_gfx_text(screen, x + (156 - (int)strlen(label) * 6) / 2, y + 64, 1, label, 0);
        }
        FILE* file = fopen(argv[1], "wb"); assert(file != NULL);
        fprintf(file, "P5\n%d %d\n255\n", WIDTH, HEIGHT);
        assert(fwrite(screen, 1, sizeof(screen), file) == sizeof(screen)); assert(fclose(file) == 0);
        assert(outside == 0);
    }
    printf("GFX: %d icons at %zu sizes, 4-bit states, padding, transparency, mirrored chevrons and clipping passed\n",
           FOLIO_ICON_COUNT, size_count);
    return 0;
}
