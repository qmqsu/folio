#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "folio_gfx.h"

#define WIDTH 684
#define HEIGHT 1216
#ifdef ESP_PLATFORM
// Exercise the packed device path too. Use the driver's point transform as
// the reference, independent of the renderer's rectangle transform.
static uint8_t screen[WIDTH * HEIGHT / 2], expected[sizeof(screen)];
static int rotation;
int epd_get_rotation(void) { return rotation; }
int epd_rotated_display_width(void) { return rotation % 2 ? WIDTH : HEIGHT; }
int epd_rotated_display_height(void) { return rotation % 2 ? HEIGHT : WIDTH; }
void epd_draw_pixel(int x, int y, uint8_t color, uint8_t* fb) {
    assert(fb == expected); // Packed rectangles must not use per-pixel callbacks.
    assert(x >= 0 && x < epd_rotated_display_width());
    assert(y >= 0 && y < epd_rotated_display_height());
    int px = x, py = y;
    switch (rotation) {
        case EPD_ROT_PORTRAIT: px = epd_width() - 1 - y; py = x; break;
        case EPD_ROT_INVERTED_LANDSCAPE: px = epd_width() - 1 - x; py = epd_height() - 1 - y; break;
        case EPD_ROT_INVERTED_PORTRAIT: px = y; py = epd_height() - 1 - x; break;
    }
    uint8_t* byte = fb + ((size_t)py * epd_width() + px) / 2;
    int shift = (px & 1) * 4;
    *byte = (*byte & ~(15 << shift)) | ((color >> 4) << shift);
}

// Direct pixel-center distance check, including the inset for an outline.
static bool inside(EpdRect r, int radius, int inset, int x, int y) {
    int side = r.width < r.height ? r.width : r.height;
    if (inset > (side - 1) / 2) return false;
    if (radius > side / 2) radius = side / 2;
    int64_t u = (int64_t)x - r.x, v = (int64_t)y - r.y;
    if (u < inset || u >= r.width - inset || v < inset || v >= r.height - inset) return false;
    if (radius <= inset) return true;
    int64_t dx = radius - (u < r.width / 2 ? u : r.width - 1 - u);
    int64_t dy = radius - (v < r.height / 2 ? v : r.height - 1 - v);
    dx = dx > 0 ? 2 * dx - 1 : 0;
    dy = dy > 0 ? 2 * dy - 1 : 0;
    int64_t diameter = 2 * (radius - inset);
    return dx * dx + dy * dy <= diameter * diameter;
}

static void check_packed(EpdRect r, int radius, int stroke, uint8_t color) {
    memset(screen, 0xa5, sizeof(screen));
    memcpy(expected, screen, sizeof(screen));
    for (int y = r.y < 0 ? 0 : r.y; y < epd_rotated_display_height() && y < (int64_t)r.y + r.height; ++y)
        for (int x = r.x < 0 ? 0 : r.x; x < epd_rotated_display_width() && x < (int64_t)r.x + r.width; ++x)
            if (inside(r, radius, 0, x, y) && (!stroke || !inside(r, radius, stroke, x, y)))
                epd_draw_pixel(x, y, color, expected);
    if (stroke) folio_gfx_round_rect(screen, r, radius, color, stroke);
    else if (radius) folio_gfx_fill_round_rect(screen, r, radius, color);
    else folio_gfx_fill_rect(screen, r, color);
    assert(memcmp(expected, screen, sizeof(screen)) == 0);
}

static void check_overlay(int w, int h) {
    static uint8_t overlay[WIDTH * HEIGHT];
    memset(screen, 0xa5, sizeof(screen));
    memcpy(expected, screen, sizeof(screen));
    assert(!folio_gfx_blend_overlay(screen, overlay, w-1, h, rotation));
    assert(!memcmp(screen, expected, sizeof(screen)));
    for (int y=0; y<h; ++y) for (int x=0; x<w; ++x) {
        unsigned gray = (x + y * 7) & 15, alpha = (x * 5 + y * 2) & 15;
        overlay[y*w+x] = (gray << 4) | alpha;
        int px = (rotation & 1) ? y : x;
        if (rotation == EPD_ROT_PORTRAIT || rotation == EPD_ROT_INVERTED_LANDSCAPE)
            px = epd_width() - 1 - px;
        unsigned paper = (px & 1) ? 10 : 5;
        unsigned result = (paper*(15-alpha) + gray*alpha + 7)/15;
        epd_draw_pixel(x,y,result<<4,expected);
    }
    assert(folio_gfx_blend_overlay(screen,overlay,w,h,rotation));
    assert(!memcmp(screen, expected, sizeof(screen)));
    // Change between portrait and landscape without selecting the file again.
    memset(overlay, 0x0f, sizeof(overlay));
    memset(screen, 0xff, sizeof(screen));
    memcpy(expected, screen, sizeof(screen));
    int dw = w > h ? h*h/w : w, dh = w > h ? h : w*w/h;
    for (int y=0; y<dh; ++y) for (int x=0; x<dw; ++x)
        epd_draw_pixel(x+(w-dw)/2,y+(h-dh)/2,0,expected);
    assert(folio_gfx_blend_overlay(screen,overlay,h,w,rotation));
    assert(!memcmp(screen, expected, sizeof(screen)));

    // The lock artwork uses the same glass coordinates for every page rotation.
    memset(overlay, 0, sizeof(overlay));
    overlay[20 * WIDTH + 610] = 0x0f;
    overlay[21 * WIDTH + 610] = 0x6f;
    memset(screen, 0xff, sizeof(screen));
    memcpy(expected, screen, sizeof(screen));
    expected[((WIDTH - 1 - 610) * HEIGHT + 20) / 2] = 0x60;
    assert(folio_gfx_blend_overlay(screen, overlay, WIDTH, HEIGHT, EPD_ROT_INVERTED_PORTRAIT));
    assert(!memcmp(screen, expected, sizeof(screen)));
}

int main(void) {
    unsigned count = 0;
    for (rotation = EPD_ROT_LANDSCAPE; rotation <= EPD_ROT_INVERTED_PORTRAIT; ++rotation) {
        int w = epd_rotated_display_width(), h = epd_rotated_display_height();
        check_overlay(w,h);
        // Neighboring 3x3 cells exercise paired writes and shared edge bytes.
        memset(screen, 0xa5, sizeof(screen));
        memcpy(expected, screen, sizeof(screen));
        for (int gray = 0; gray < 16; ++gray) {
            EpdRect cell = {3 * (gray % 4), 3 * (gray / 4), 3, 3};
            uint8_t color = (uint8_t)(gray * 16 + 15 - gray);
            folio_gfx_fill_rect(screen, cell, color);
            for (int y = cell.y; y < cell.y + 3; ++y)
                for (int x = cell.x; x < cell.x + 3; ++x)
                    epd_draw_pixel(x, y, color, expected);
        }
        assert(memcmp(expected, screen, sizeof(screen)) == 0);
        EpdRect cases[] = {
            {0,0,w,h}, {1,1,1,1}, {2,2,1,1}, {1,0,2,3}, {0,1,3,2},
            {24,640,636,404}, {11,23,17,14}, {-9,1,42,27}, {3,-8,17,34},
            {w-21,h-19,31,30}, {w-1,h-1,2,2}, {w,h,4,4},
            {INT_MIN,INT_MIN,INT_MAX,INT_MAX}, {INT_MAX,INT_MAX,INT_MAX,INT_MAX},
            {8-INT_MAX,7-INT_MAX,INT_MAX,INT_MAX}, {w-9,h-10,INT_MAX,INT_MAX},
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
            check_packed(cases[i], 0, 0, (uint8_t)(i * 16 + 3));
            check_packed(cases[i], 12, 0, 0xff);
            check_packed(cases[i], 6, 2, 0x74);
            check_packed(cases[i], INT_MAX, 3, 0x00);
            count += 4;
        }
    }
    printf("GFX packed: %u rectangle comparisons plus 16 gray levels in all four orientations passed\n", count);
    return 0;
}
#else
#define WHITE 255
#define INK 0x70
static uint8_t screen[WIDTH * HEIGHT], outer[WIDTH * HEIGHT], border[WIDTH * HEIGHT];
static EpdRect allowed;
static unsigned writes;
int epd_rotated_display_width(void) { return WIDTH; }
int epd_rotated_display_height(void) { return HEIGHT; }
void epd_draw_pixel(int x,int y,uint8_t color,uint8_t* fb) {
    assert(x>=0 && x<WIDTH && y>=0 && y<HEIGHT);
    assert((int64_t)x>=allowed.x && (int64_t)x<(int64_t)allowed.x+allowed.width);
    assert((int64_t)y>=allowed.y && (int64_t)y<(int64_t)allowed.y+allowed.height);
    assert(color==INK);
    fb[(size_t)y*WIDTH+x]=color; ++writes;
}
void epd_fill_rect(EpdRect r,uint8_t color,uint8_t* fb) {
    for(int y=r.y;y<r.y+r.height;y++)for(int x=r.x;x<r.x+r.width;x++)epd_draw_pixel(x,y,color,fb);
}
void epd_draw_rect(EpdRect r,uint8_t color,uint8_t* fb) {
    for(int y=r.y;y<r.y+r.height;y++)for(int x=r.x;x<r.x+r.width;x++)
        if(x==r.x || y==r.y || x==r.x+r.width-1 || y==r.y+r.height-1)epd_draw_pixel(x,y,color,fb);
}
static void clear(uint8_t* fb) { memset(fb,WHITE,sizeof(screen));writes=0; }
static bool marked(const uint8_t* fb,EpdRect r,int x,int y) { return fb[(size_t)(r.y+y)*WIDTH+r.x+x]==INK; }
static void symmetric(const uint8_t* fb,EpdRect r) {
    for(int y=0;y<r.height;y++)for(int x=0;x<r.width;x++) {
        bool value=marked(fb,r,x,y);
        assert(value==marked(fb,r,r.width-1-x,y));
        assert(value==marked(fb,r,x,r.height-1-y));
    }
}
static void check_case(int width,int height,int radius,int thickness) {
    EpdRect r={10,20,width,height};allowed=r;
    clear(outer);folio_gfx_fill_round_rect(outer,r,radius,INK);assert(writes>0);symmetric(outer,r);
    clear(border);folio_gfx_round_rect(border,r,radius,INK,thickness);assert(writes>0);symmetric(border,r);
    int side=width<height?width:height;
    int clamped=radius<0?0:radius>side/2?side/2:radius;
    // Clamping must produce the exact same footprint as a caller-clamped radius.
    clear(screen);folio_gfx_fill_round_rect(screen,r,clamped,INK);
    for(int y=0;y<height;y++)for(int x=0;x<width;x++)assert(marked(screen,r,x,y)==marked(outer,r,x,y));
    // The inward stroke and rounded interior partition the filled shape without
    // overwriting its background: a useful contract for selected UI controls.
    clear(screen);
    if(thickness<=(side-1)/2) {
        EpdRect inner={r.x+thickness,r.y+thickness,width-2*thickness,height-2*thickness};
        folio_gfx_fill_round_rect(screen,inner,clamped-thickness,INK);
    }
    for(int y=0;y<height;y++)for(int x=0;x<width;x++) {
        bool fill=marked(outer,r,x,y),line=marked(border,r,x,y),inner=marked(screen,r,x,y);
        assert(!(line && inner)); assert(fill==(line || inner));
    }
}
static void explicit_mask(void) {
    const char* mask[]={"..####..",".######.","########","########","########","########",".######.","..####.."};
    allowed=(EpdRect){10,20,8,8};clear(screen);folio_gfx_fill_round_rect(screen,allowed,4,INK);
    for(int y=0;y<8;y++)for(int x=0;x<8;x++)assert(marked(screen,allowed,x,y)==(mask[y][x]=='#'));
    // For radius zero the exact border includes every edge and no center pixel.
    clear(screen);allowed=(EpdRect){20,20,30,20};folio_gfx_round_rect(screen,allowed,0,INK,2);
    for(int y=0;y<20;y++)for(int x=0;x<30;x++)assert(marked(screen,allowed,x,y)==(x<2 || x>=28 || y<2 || y>=18));
}
int main(void) {
    const int sizes[]={1,2,3,4,7,8,13,24,25,73};
    const int radii[]={-1,0,1,4,12,INT_MAX};
    const int widths[]={1,2,4,12,INT_MAX};
    unsigned cases=0;
    for(unsigned wi=0;wi<sizeof(sizes)/sizeof(*sizes);wi++)
        for(unsigned hi=0;hi<sizeof(sizes)/sizeof(*sizes);hi++)
            for(unsigned ri=0;ri<sizeof(radii)/sizeof(*radii);ri++)
                for(unsigned ti=0;ti<sizeof(widths)/sizeof(*widths);ti++) {
                    check_case(sizes[wi],sizes[hi],radii[ri],widths[ti]);++cases;
                }
    explicit_mask();
    const EpdRect edges[]={{-15,-9,30,40},{WIDTH-15,HEIGHT-19,30,40},{-100,-100,20,20},
        {INT_MAX,INT_MAX,INT_MAX,INT_MAX},{INT_MIN,INT_MIN,INT_MAX,INT_MAX},{-10,-10,INT_MAX,INT_MAX}};
    for(unsigned i=0;i<sizeof(edges)/sizeof(*edges);i++) {
        allowed=edges[i];clear(screen);folio_gfx_fill_round_rect(screen,allowed,12,INK);
        folio_gfx_round_rect(screen,allowed,INT_MAX,INK,2);
    }
    allowed=(EpdRect){10,10,20,20};clear(screen);
    folio_gfx_round_rect(screen,allowed,12,INK,0);folio_gfx_round_rect(screen,allowed,12,INK,-1);
    folio_gfx_fill_round_rect(NULL,allowed,12,INK);folio_gfx_round_rect(NULL,allowed,12,INK,1);
    folio_gfx_fill_round_rect(screen,(EpdRect){10,10,0,20},12,INK);
    folio_gfx_round_rect(screen,(EpdRect){10,10,20,-1},12,INK,1);assert(writes==0);
    printf("GFX rounded rectangles: %u fill/stroke combinations; symmetry, exact masks, inward borders, radius clamp, clipping and empty inputs passed\n",cases);
    return 0;
}
#endif
