#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "folio_gfx.h"

#define WIDTH 684
#define HEIGHT (16 + 96 * ((FOLIO_ICON_COUNT + 3) / 4))
static uint8_t screen[WIDTH * HEIGHT];
static unsigned outside, writes;
int epd_rotated_display_width(void) { return WIDTH; }
int epd_rotated_display_height(void) { return HEIGHT; }
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* fb) {
    if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT) { ++outside; return; }
    fb[(size_t)y * WIDTH + x] = color;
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

int main(int argc, char** argv) {
    const int sizes[] = {8, 12, 24, 36, 48, 64, 128, 256};
    for (int icon = 0; icon < FOLIO_ICON_COUNT; ++icon) {
        for (size_t size = 0; size < sizeof(sizes) / sizeof(sizes[0]); ++size) {
            memset(screen, 255, sizeof(screen));
            EpdRect rect = {20, 20, sizes[size], sizes[size]};
            folio_gfx_icon(screen, rect, (folio_icon_t)icon, 0x40);
            unsigned painted = 0;
            for (int y = 0; y < HEIGHT; ++y) for (int x = 0; x < WIDTH; ++x) {
                if (screen[(size_t)y * WIDTH + x] == 255) continue;
                assert(screen[(size_t)y * WIDTH + x] == 0x40);
                assert(x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height);
                ++painted;
            }
            assert(painted > 0);
        }
    }
    // Edge clipping must not rely on EPDiy's internals or write outside the buffer.
    folio_gfx_icon(screen, (EpdRect){-20, -20, 48, 48}, FOLIO_ICON_POWER, 0);
    folio_gfx_icon(screen, (EpdRect){WIDTH-20, HEIGHT-20, 48, 48}, FOLIO_ICON_BOOK, 0);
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
        static const char* labels[] = {"BACK", "CHEVRON LEFT", "CHEVRON RIGHT", "GRID", "LIST", "BOOK", "BOOKMARK", "TYPE", "SETTINGS", "REFRESH", "POWER", "LOCK", "CHECK", "PLUS", "MINUS", "CLOSE", "HOME", "WI-FI", "SYNC", "BOOKMARK ADD", "BOOKMARK REMOVE"};
        _Static_assert(sizeof(labels)/sizeof(labels[0])==FOLIO_ICON_COUNT,"preview label for each icon");
        memset(screen, 255, sizeof(screen));
        for (int i = 0; i < FOLIO_ICON_COUNT; ++i) {
            int x = 16 + (i % 4) * 164, y = 12 + (i / 4) * 96;
            folio_gfx_icon(screen, (EpdRect){x+54,y,48,48}, (folio_icon_t)i, 0);
            folio_gfx_text(screen, x + (156 - (int)strlen(labels[i]) * 6) / 2, y + 64, 1, labels[i], 0);
        }
        FILE* file = fopen(argv[1], "wb"); assert(file != NULL);
        fprintf(file, "P5\n%d %d\n255\n", WIDTH, HEIGHT);
        assert(fwrite(screen, 1, sizeof(screen), file) == sizeof(screen)); assert(fclose(file) == 0);
        assert(outside == 0);
    }
    printf("GFX: %d icons at 8 sizes stay within their rectangles; edge strokes clip safely\n", FOLIO_ICON_COUNT);
    return 0;
}
