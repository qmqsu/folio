#include "folio_gfx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

// Compact, authored 5x7 fallback alphabet for recovery and font setup screens.
// Reading text uses the user-selected TrueType font.
static const uint8_t s_ascii[46][7] = {
    {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14},
    {30,17,17,17,17,17,30}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
    {7,2,2,2,18,18,12}, {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4}, {17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4}, {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
    {14,17,17,15,1,1,14}, {0,0,0,0,0,4,0}, {0,0,0,0,0,4,8},
    {0,4,4,31,4,4,0}, {0,0,0,31,0,0,0}, {0,0,0,0,0,0,0}, {31,17,2,4,4,0,4},
    {1,1,2,4,8,16,16}, {0,4,4,0,4,4,0},
    {10,10,31,10,31,10,10}, {0,0,0,0,0,0,31},
};
// Recovery credentials and URLs are case sensitive; never fold them to caps.
static const uint8_t s_lowercase[26][7] = {
    {0,0,14,1,15,17,15}, {16,16,30,17,17,17,30}, {0,0,14,17,16,17,14},
    {1,1,15,17,17,17,15}, {0,0,14,17,31,16,14}, {6,9,8,28,8,8,8},
    {0,15,17,17,15,1,14}, {16,16,30,17,17,17,17}, {4,0,12,4,4,4,14},
    {2,0,6,2,2,18,12}, {16,16,18,20,24,20,18}, {12,4,4,4,4,4,14},
    {0,0,26,21,21,21,21}, {0,0,30,17,17,17,17}, {0,0,14,17,17,17,14},
    {0,30,17,17,30,16,16}, {0,15,17,17,15,1,1}, {0,0,22,25,16,16,16},
    {0,0,15,16,14,1,30}, {8,8,28,8,8,9,6}, {0,0,17,17,17,19,13},
    {0,0,17,17,17,10,4}, {0,0,17,17,21,21,10}, {0,0,17,10,4,10,17},
    {0,17,17,17,15,1,14}, {0,0,31,2,4,8,31},
};

static const uint8_t* glyph_for(char ch) {
    if (ch >= 'a' && ch <= 'z') return s_lowercase[ch-'a'];
    if (ch >= 'A' && ch <= 'Z') return s_ascii[ch - 'A'];
    if (ch >= '0' && ch <= '9') return s_ascii[26 + ch - '0'];
    switch (ch) {
        case '.': return s_ascii[36];
        case ',': return s_ascii[37];
        case '+': return s_ascii[38];
        case '-': return s_ascii[39];
        case ' ': return s_ascii[40];
        case '?': return s_ascii[41];
        case '/': return s_ascii[42];
        case ':': return s_ascii[43];
        case '#': return s_ascii[44];
        case '_': return s_ascii[45];
        default: return s_ascii[41];
    }
}

void folio_gfx_text(uint8_t* fb, int x, int y, int scale, const char* text, uint8_t color) {
    if (fb == NULL || text == NULL || scale < 1 || scale > 8) return;
    int cursor = x;
    int width = epd_rotated_display_width(), height = epd_rotated_display_height();
    for (const char* p = text; *p; ++p) {
        if (y >= height) break;
        if (*p == '\n') {
            cursor = x;
            y += 9 * scale;
            continue;
        }
        if (cursor >= width) continue;
        const uint8_t* glyph = glyph_for(*p);
        for (int row = 0; row < 7; ++row) {
            for (int col = 0; col < 5; ++col) {
                if ((glyph[row] & (1u << (4 - col))) != 0) {
                    folio_gfx_fill_rect(fb, (EpdRect){cursor + col * scale, y + row * scale,
                                                       scale, scale}, color);
                }
            }
        }
        cursor += 6 * scale;
    }
}

void folio_gfx_rule(uint8_t* fb, int x, int y, int width, uint8_t color) {
    folio_gfx_fill_rect(fb, (EpdRect){x, y, width, 2}, color);
}

void folio_gfx_outline(uint8_t* fb, EpdRect rect, uint8_t color) {
    folio_gfx_round_rect(fb, rect, 0, color, 1);
}

bool folio_gfx_blend_overlay(uint8_t* fb, const uint8_t* pixels, unsigned sw, unsigned sh,
                             enum EpdRotation rotation) {
    // Canvas dimensions follow the overlay transform, independent of the page.
    bool portrait = rotation == EPD_ROT_PORTRAIT || rotation == EPD_ROT_INVERTED_PORTRAIT;
    int w = portrait ? epd_height() : epd_width();
    int h = portrait ? epd_width() : epd_height();
    if (!fb || !pixels || w <= 0 || h <= 0 || (unsigned)rotation > EPD_ROT_INVERTED_PORTRAIT)
        return false;
    bool resized = sw != (unsigned)w || sh != (unsigned)h;
    if (resized && (sw != (unsigned)h || sh != (unsigned)w)) return false;

    // Older caches may have been prepared on a landscape canvas.
    int dw = w, dh = h;
    if (resized) {
        if (w > h) dw = (int)(sw * h / sh);
        else dh = (int)(sh * w / sw);
    }
    if (!dw || !dh) return false;
    int turn = rotation;
#ifndef ESP_PLATFORM
    // The preview framebuffer is byte-per-pixel in upright glass coordinates.
    turn = (turn + 1) % 4;
#endif
    int origin = 0, dx = 1, dy = w;
    switch (turn) {
        case EPD_ROT_PORTRAIT: origin = h - 1; dx = h; dy = -1; break;
        case EPD_ROT_INVERTED_LANDSCAPE: origin = w*h - 1; dx = -1; dy = -w; break;
        case EPD_ROT_INVERTED_PORTRAIT: origin = (w - 1)*h; dx = -h; dy = 1; break;
        default: break;
    }
    origin += (w - dw)/2 * dx + (h - dh)/2 * dy;
    for (int y = 0; y < dh; ++y) {
        const uint8_t* row = pixels + (size_t)(resized ? (unsigned)y * sh / dh : (unsigned)y) * sw;
        int pos = origin + y * dy;
        for (int x = 0; x < dw; ++x, pos += dx) {
            uint8_t pixel = row[resized ? (unsigned)x * sw / dw : (unsigned)x];
            unsigned alpha = pixel & 15;
            if (!alpha) continue;
#ifdef ESP_PLATFORM
            uint8_t* pair = fb + pos / 2;
            unsigned shift = (pos & 1) * 4;
            unsigned paper = (*pair >> shift) & 15;
#else
            unsigned paper = fb[pos] >> 4;
#endif
            unsigned gray = ((pixel >> 4) * alpha + paper * (15 - alpha) + 7) / 15;
#ifdef ESP_PLATFORM
            *pair = (uint8_t)((*pair & ~(15u << shift)) | (gray << shift));
#else
            fb[pos] = (uint8_t)(gray * 17);
#endif
        }
    }
    return true;
}

static int round_radius(EpdRect rect, int radius) {
    int limit = (rect.width < rect.height ? rect.width : rect.height) / 2;
    if (radius < 0) return 0;
    return radius > limit ? limit : radius;
}

// Find the first included pixel center in this row's quarter-circle. Doubled
// coordinates keep the two sides symmetric for both odd and even dimensions.
static int round_inset(int height, int radius, int row) {
    int edge = row < height - 1 - row ? row : height - 1 - row;
    if (edge >= radius) return 0;
    int low = 0, high = radius;
    int64_t r = (int64_t)radius * 2, dy = r - 1 - (int64_t)edge * 2;
    while (low < high) {
        int middle = low + (high - low) / 2;
        int64_t dx = r - 1 - (int64_t)middle * 2;
        if (dx * dx + dy * dy <= r * r) high = middle;
        else low = middle + 1;
    }
    return low;
}

static void round_span(uint8_t* fb, int screen_width, int64_t left, int64_t right, int y, uint8_t color) {
    if (left < 0) left = 0;
    if (right > screen_width) right = screen_width;
    if (left >= right) return;
#ifdef ESP_PLATFORM
    // EPDiy stores even x in the low nibble and odd x in the high nibble.
    uint8_t* row = fb + (size_t)y * (screen_width / 2);
    int start = (int)left, end = (int)right;
    if (start & 1) {
        row[start / 2] = (row[start / 2] & 0x0f) | (color & 0xf0);
        ++start;
    }
    if (end & 1) {
        row[end / 2] = (row[end / 2] & 0xf0) | (color >> 4);
        --end;
    }
    if (start < end) memset(row + start / 2, (color >> 4) * 17, (end - start) / 2);
#else
    // The host UI preview uses a byte per pixel in logical coordinates.
    for (int x = (int)left; x < (int)right; ++x) epd_draw_pixel(x, y, color, fb);
#endif
}

static void round_rect_draw(uint8_t* fb, EpdRect rect, int radius, uint8_t color,
                           int thickness, bool fill) {
    if (fb == NULL || rect.width <= 0 || rect.height <= 0 || (!fill && thickness <= 0)) return;
    int screen_width = epd_rotated_display_width();
    int screen_height = epd_rotated_display_height();
    if (rect.x >= screen_width || rect.y >= screen_height ||
        rect.x <= -rect.width || rect.y <= -rect.height) return;
#ifdef ESP_PLATFORM
    // Rotate the whole shape once. Only visible rectangles reach this point,
    // so the reflected origins fit in int even for INT_MAX dimensions.
    int mirror_x = screen_width - rect.width - rect.x;
    int mirror_y = screen_height - rect.height - rect.y;
    switch (epd_get_rotation()) {
        case EPD_ROT_LANDSCAPE: break;
        case EPD_ROT_PORTRAIT:
            rect = (EpdRect){mirror_y, rect.x, rect.height, rect.width}; break;
        case EPD_ROT_INVERTED_LANDSCAPE:
            rect = (EpdRect){mirror_x, mirror_y, rect.width, rect.height}; break;
        case EPD_ROT_INVERTED_PORTRAIT:
            rect = (EpdRect){rect.y, mirror_x, rect.height, rect.width}; break;
        default: return;
    }
    screen_width = epd_width();
    screen_height = epd_height();
#endif
    int64_t top = rect.y, bottom = top + rect.height;
    if (top < 0) top = 0;
    if (bottom > screen_height) bottom = screen_height;
    if (top >= bottom) return;
    radius = round_radius(rect, radius);
    int side = rect.width < rect.height ? rect.width : rect.height;
    // Compare before doubling so even INT_MAX thickness is harmless.
    bool has_inner = !fill && thickness <= (side - 1) / 2;
    int inner_height = has_inner ? rect.height - 2 * thickness : 0;
    int inner_radius = has_inner && radius > thickness ? radius - thickness : 0;
    for (int64_t y = top; y < bottom; ++y) {
        int row = (int)(y - rect.y);
        int inset = round_inset(rect.height, radius, row);
        int64_t left = (int64_t)rect.x + inset, right = (int64_t)rect.x + rect.width - inset;
        if (has_inner && row >= thickness && row < rect.height - thickness) {
            int inner_inset = round_inset(inner_height, inner_radius, row - thickness);
            int64_t inner_left = (int64_t)rect.x + thickness + inner_inset;
            int64_t inner_right = (int64_t)rect.x + rect.width - thickness - inner_inset;
            round_span(fb, screen_width, left, inner_left < right ? inner_left : right, (int)y, color);
            round_span(fb, screen_width, inner_right > left ? inner_right : left, right, (int)y, color);
        } else round_span(fb, screen_width, left, right, (int)y, color);
    }
}

void folio_gfx_fill_rect(uint8_t* fb, EpdRect rect, uint8_t color) {
    round_rect_draw(fb, rect, 0, color, 0, true);
}

void folio_gfx_fill_round_rect(uint8_t* fb, EpdRect rect, int radius, uint8_t color) {
    round_rect_draw(fb, rect, radius, color, 0, true);
}

void folio_gfx_round_rect(uint8_t* fb, EpdRect rect, int radius,
                          uint8_t color, int thickness) {
    round_rect_draw(fb, rect, radius, color, thickness, false);
}

static void stroke_pixel(uint8_t* fb, int x, int y, uint8_t color, int thickness) {
    int start = -(thickness / 2);
    int right = epd_rotated_display_width(), bottom = epd_rotated_display_height();
    for (int dy = start; dy < start + thickness; ++dy) {
        for (int dx = start; dx < start + thickness; ++dx) {
            int xx = x + dx, yy = y + dy;
            if (xx >= 0 && yy >= 0 && xx < right && yy < bottom)
                epd_draw_pixel(xx, yy, color, fb);
        }
    }
}

void folio_gfx_line(uint8_t* fb, int x1, int y1, int x2, int y2,
                    uint8_t color, int thickness) {
    if (fb == NULL || thickness < 1 || thickness > 16) return;
    // UI coordinates are tiny. Reject nonsensical inputs before abs/arithmetic.
    if (x1 < -32768 || x1 > 32767 || x2 < -32768 || x2 > 32767 ||
        y1 < -32768 || y1 > 32767 || y2 < -32768 || y2 > 32767) return;
    if (x1 == x2 || y1 == y2) {
        // The union of the square pen footprints is a single rectangle.
        int left = (x1 < x2 ? x1 : x2) - thickness / 2;
        int top = (y1 < y2 ? y1 : y2) - thickness / 2;
        folio_gfx_fill_rect(fb, (EpdRect){left, top, abs(x2 - x1) + thickness,
                                          abs(y2 - y1) + thickness}, color);
        return;
    }
    int dx = abs(x2 - x1), sx = x1 < x2 ? 1 : -1;
    int dy = -abs(y2 - y1), sy = y1 < y2 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        stroke_pixel(fb, x1, y1, color, thickness);
        if (x1 == x2 && y1 == y2) break;
        int doubled = error * 2;
        if (doubled >= dy) { error += dy; x1 += sx; }
        if (doubled <= dx) { error += dx; y1 += sy; }
    }
}

void folio_gfx_circle(uint8_t* fb, int x, int y, int radius,
                      uint8_t color, int thickness) {
    if (fb == NULL || radius < 0 || radius > 1024 || thickness < 1 || thickness > 16 ||
        x < -32768 || x > 32767 || y < -32768 || y > 32767) return;
    int dx = radius, dy = 0, error = 1 - radius;
    do {
        stroke_pixel(fb, x + dx, y + dy, color, thickness);
        stroke_pixel(fb, x + dy, y + dx, color, thickness);
        stroke_pixel(fb, x - dy, y + dx, color, thickness);
        stroke_pixel(fb, x - dx, y + dy, color, thickness);
        stroke_pixel(fb, x - dx, y - dy, color, thickness);
        stroke_pixel(fb, x - dy, y - dx, color, thickness);
        stroke_pixel(fb, x + dy, y - dx, color, thickness);
        stroke_pixel(fb, x + dx, y - dy, color, thickness);
        ++dy;
        if (error < 0) error += 2 * dy + 1;
        else { --dx; error += 2 * (dy - dx) + 1; }
    } while (dy <= dx);
}

// Native artwork lives on a 24-unit grid. Quarter-unit coordinates retain
// optical spacing at small sizes without a separate set of bitmap assets.
typedef enum { PATH_END, PATH_MOVE, PATH_LINE, PATH_QUAD, PATH_RING, PATH_DOT } icon_op_t;
typedef struct { uint8_t op, x, y, a, b; } icon_step_t;

#define U(v) ((uint8_t)((v) * 4))
#define M(x,y) {PATH_MOVE,U(x),U(y),0,0}
#define L(x,y) {PATH_LINE,U(x),U(y),0,0}
#define Q(a,b,x,y) {PATH_QUAD,U(x),U(y),U(a),U(b)}
#define RING(x,y,r) {PATH_RING,U(x),U(y),U(r),0}
#define DOT(x,y,r) {PATH_DOT,U(x),U(y),U(r),0}
#define BOX(x,y,w,h,r) M(x+r,y), L(x+w-r,y), Q(x+w,y,x+w,y+r), L(x+w,y+h-r), \
    Q(x+w,y+h,x+w-r,y+h), L(x+r,y+h), Q(x,y+h,x,y+h-r), L(x,y+r), Q(x,y,x+r,y)
#define RIBBON M(5,21), L(5,5), Q(5,3,7,3), L(17,3), Q(19,3,19,5), \
    L(19,21), L(12,16.75), L(5,21)
#define ART(...) (const icon_step_t[]){__VA_ARGS__,{PATH_END,0,0,0,0}}

// The right chevron is reflected at output, including its edge shades.
static const icon_step_t* const s_icons[FOLIO_ICON_COUNT] = {
    [FOLIO_ICON_CLOCK] = ART(RING(12,12,9), M(12,6.25), L(12,12.25), L(16,14.5)),
    [FOLIO_ICON_CARD] = ART(M(5,9), L(11,3), L(17.5,3), Q(19,3,19,4.5), L(19,19.5), Q(19,21,17.5,21),
        L(6.5,21), Q(5,21,5,19.5), L(5,9), M(10,8), L(10,10), M(13,6.5), L(13,10), M(16,6.5), L(16,10)),
    [FOLIO_ICON_UPGRADE] = ART(M(12,15.75), L(12,3), M(6.5,8.5), L(12,3), L(17.5,8.5), M(3.75,15.5),
        L(3.75,18.25), Q(3.75,20.5,6,20.5), L(18,20.5), Q(20.25,20.5,20.25,18.25), L(20.25,15.5)),
    [FOLIO_ICON_COVER] = ART(BOX(4.5,2.5,15,19,1.75), M(8,2.5), L(8,21.25), M(11,7), L(16.5,7),
        M(11,10), L(14,10)),
    [FOLIO_ICON_TEXT_PAGE] = ART(BOX(4.5,2.5,15,19,1.75), M(8,7), L(16,7), M(8,10.5), L(16,10.5),
        M(8,14), L(16,14), M(8,17.5), L(12,17.5)),
    [FOLIO_ICON_OVERLAY] = ART(M(5.5,16.25), L(4.5,16.25), Q(3,16.25,3,14.75), L(3,4.5), Q(3,3,4.5,3),
        L(14.75,3), Q(16.25,3,16.25,4.5), L(16.25,5.5), BOX(8,8,13,13,1.5), M(8.25,18.5), L(12.5,14.25), L(15.5,17.25), L(18.75,14), L(21,16.25), DOT(16.5,11.75,1)),
    [FOLIO_ICON_SPLIT_LR] = ART(BOX(4.25,2.5,15.5,19,2), M(12,3), L(12,21), M(9,10), L(7,12), L(9,14),
        M(15,10), L(17,12), L(15,14)),
    [FOLIO_ICON_SPLIT_TB] = ART(BOX(4.25,2.5,15.5,19,2), M(4.5,12), L(19.5,12), M(9.75,8.25), L(12,6),
        L(14.25,8.25), M(9.75,15.75), L(12,18), L(14.25,15.75)),
    [FOLIO_ICON_BACK] = ART(M(20,12), L(4,12), M(11,5), L(4,12), L(11,19)),
    [FOLIO_ICON_CHEVRON_LEFT] = ART(M(15.25,5.5), L(8.75,12), L(15.25,18.5)),
    [FOLIO_ICON_GRID] = ART(BOX(3.5,3.5,6.5,6.5,1.5), BOX(14,3.5,6.5,6.5,1.5),
                             BOX(3.5,14,6.5,6.5,1.5), BOX(14,14,6.5,6.5,1.5)),
    [FOLIO_ICON_LIST] = ART(DOT(4.5,5.5,1.25), M(9,5.5), L(20.5,5.5),
                             DOT(4.5,12,1.25), M(9,12), L(20.5,12),
                             DOT(4.5,18.5,1.25), M(9,18.5), L(20.5,18.5)),
    [FOLIO_ICON_BOOK] = ART(
        M(12,6.25), Q(8.25,3.25,2.5,4.25), L(2.5,18.5),
        Q(8,17.5,12,20.5), Q(16,17.5,21.5,18.5), L(21.5,4.25),
        Q(15.75,3.25,12,6.25), L(12,20)),
    [FOLIO_ICON_BOOKMARK] = ART(RIBBON),
    [FOLIO_ICON_BOOKMARK_ADD] = ART(RIBBON, M(8.5,10), L(15.5,10), M(12,6.5), L(12,13.5)),
    [FOLIO_ICON_BOOKMARK_REMOVE] = ART(RIBBON, M(8.5,10), L(15.5,10)),
    [FOLIO_ICON_TYPE] = ART(
        M(2,19.25), L(7.5,4.75), L(13,19.25), M(3.75,14.5), L(11.25,14.5),
        M(21.75,11), L(21.75,19.25), M(21.75,15.25),
        Q(21.75,11,18.5,11), Q(15.25,11,15.25,15.25),
        Q(15.25,19.5,18.5,19.5), Q(21.75,19.5,21.75,15.25)),
    [FOLIO_ICON_SETTINGS] = ART(
        M(3,5), L(5.75,5), RING(8,5,2.25), M(10.25,5), L(21,5),
        M(3,12), L(13.75,12), RING(16,12,2.25), M(18.25,12), L(21,12),
        M(3,19), L(7.75,19), RING(10,19,2.25), M(12.25,19), L(21,19)),
    [FOLIO_ICON_REFRESH] = ART(
        M(20,8.75), Q(17.5,3.5,12,3.5), Q(8.5,3.5,6,6),
        Q(3.5,8.5,3.5,12), Q(3.5,15.5,6,18), Q(8.5,20.5,12,20.5),
        Q(17.5,20.5,20,15.25), M(14.25,8.75), L(20,8.75), L(20,3)),
    [FOLIO_ICON_POWER] = ART(
        M(12,2.75), L(12,11.5), M(6.5,5.75), Q(3.5,8.25,3.5,12.25),
        Q(3.5,15.75,6,18.25), Q(8.5,20.75,12,20.75),
        Q(15.5,20.75,18,18.25), Q(20.5,15.75,20.5,12.25), Q(20.5,8.25,17.5,5.75)),
    [FOLIO_ICON_LOCK] = ART(
        BOX(4.5,10,15,11,2.25), M(7.5,10), L(7.5,7.25),
        Q(7.5,2.75,12,2.75), Q(16.5,2.75,16.5,7.25), L(16.5,10),
        DOT(12,14.5,1.25), M(12,14.5), L(12,17)),
    [FOLIO_ICON_CHECK] = ART(M(3.75,12.5), L(9.5,18), L(20.25,6.25)),
    [FOLIO_ICON_PLUS] = ART(M(4.75,12), L(19.25,12), M(12,4.75), L(12,19.25)),
    [FOLIO_ICON_MINUS] = ART(M(4.75,12), L(19.25,12)),
    [FOLIO_ICON_CLOSE] = ART(M(5.5,5.5), L(18.5,18.5), M(18.5,5.5), L(5.5,18.5)),
    [FOLIO_ICON_HOME] = ART(
        M(3.5,10.75), Q(3.5,9.5,4.5,8.75), L(10.5,3.75),
        Q(12,2.5,13.5,3.75), L(19.5,8.75), Q(20.5,9.5,20.5,10.75),
        L(20.5,18.5), Q(20.5,21,18,21), L(14.75,21), L(14.75,15.5),
        Q(14.75,14,13.25,14), L(10.75,14), Q(9.25,14,9.25,15.5),
        L(9.25,21), L(6,21), Q(3.5,21,3.5,18.5), L(3.5,10.75)),
    [FOLIO_ICON_WIFI] = ART(
        M(2,8.75), Q(6.5,4.75,12,4.75), Q(17.5,4.75,22,8.75),
        M(5.25,12), Q(8.25,9.25,12,9.25), Q(15.75,9.25,18.75,12),
        M(8.5,15.25), Q(12,12.25,15.5,15.25), DOT(12,18.75,1.5)),
    [FOLIO_ICON_SYNC] = ART(
        M(3,10.25), Q(4.25,5.75,9,5.75), L(20.5,5.75), M(17,2.25), L(20.5,5.75), L(17,9.25),
        M(21,13.75), Q(19.75,18.25,15,18.25), L(3.5,18.25), M(7,14.75), L(3.5,18.25), L(7,21.75)),
    [FOLIO_ICON_SEARCH] = ART(RING(10.25,10.25,7.25), M(15.5,15.5), L(21,21)),
    [FOLIO_ICON_FOLDER] = ART(
        M(3,17.75), L(3,6.25), Q(3,4,5.25,4), L(9.25,4), L(12.25,7),
        L(18.75,7), Q(21,7,21,9.25), L(21,17.75), Q(21,20,18.75,20),
        L(5.25,20), Q(3,20,3,17.75)),
    [FOLIO_ICON_FILE] = ART(
        M(13.5,2.75), L(6.75,2.75), Q(4.5,2.75,4.5,5), L(4.5,19), Q(4.5,21.25,6.75,21.25),
        L(17.25,21.25), Q(19.5,21.25,19.5,19), L(19.5,8.75), L(13.5,2.75),
        L(13.5,8.75), L(19.5,8.75), M(8.5,13), L(15.5,13), M(8.5,16.75), L(13,16.75)),
    [FOLIO_ICON_TRASH] = ART(
        M(3,6), L(21,6), M(9,6), L(9,3), L(15,3), L(15,6),
        M(5.25,6), L(6,19), Q(6.25,21,8.25,21), L(15.75,21), Q(17.75,21,18,19), L(18.75,6),
        M(10,10.25), L(10,16.5), M(14,10.25), L(14,16.5)),
    [FOLIO_ICON_WARNING] = ART(
        M(10.25,4.5), Q(12,1.5,13.75,4.5), L(21.25,17.75),
        Q(22.75,20.5,19.5,20.5), L(4.5,20.5), Q(1.25,20.5,2.75,17.75), L(10.25,4.5),
        M(12,9.25), L(12,13.25), DOT(12,16.75,1)),
    [FOLIO_ICON_IMAGE] = ART(
        BOX(3,4,18,16,2.5), RING(8.5,9,1.5),
        M(3.5,17), L(8,13), L(11,15.5), L(16,10.5), L(21,15.5)),
    [FOLIO_ICON_ACCOUNT] = ART(
        RING(12,7.25,4.25), M(4,20.5), Q(4.5,14.5,12,14.5), Q(19.5,14.5,20,20.5)),
    [FOLIO_ICON_DISPLAY] = ART(
        BOX(3,4,18,13,2.5), M(12,17), L(12,20.5), M(7.5,20.5), L(16.5,20.5)),
    [FOLIO_ICON_LAYOUT] = ART(
        M(3.25,5), L(11.75,5), M(7.5,5), L(7.5,13), M(5.5,13), L(9.5,13),
        M(15.75,5), L(20.75,5), M(15.75,12), L(20.75,12), M(3.25,19), L(20.75,19)),
    [FOLIO_ICON_SHELF] = ART(
        BOX(2.75,4,4.5,16,1), BOX(7.25,4,4.5,16,1), M(3,8.25), L(7,8.25),
        M(14.5,5.5), L(18.5,4.5), L(21.75,19), L(17.75,20), L(14.5,5.5)),
    [FOLIO_ICON_HOURGLASS] = ART(
        M(5,3), L(19,3), M(5,21), L(19,21), M(6,3), L(6,5.5), Q(6,9,12,12),
        Q(18,15,18,18.5), L(18,21), M(18,3), L(18,5.5), Q(18,9,12,12),
        Q(6,15,6,18.5), L(6,21), M(9,17.75), L(15,17.75)),
};

#undef ART
#undef RIBBON
#undef BOX
#undef DOT
#undef RING
#undef Q
#undef L
#undef M
#undef U

// Accumulate the union of round strokes in a small horizontal strip. Each
// pixel is written once, so a later soft edge cannot lighten an earlier join.
typedef struct {
    uint8_t coverage[512];
    int width, top, bottom;
    float radius;
} icon_strip_t;

// Approximate one pixel of edge coverage in squared-distance space. The
// solid core retains the requested ink. Only the boundary gets gray levels.
static void icon_stroke(icon_strip_t* strip, float x0, float y0, float x1, float y1,
                        float radius, float hole) {
    float reach = radius + 0.5f;
    int top = (int)((y0 < y1 ? y0 : y1) - reach);
    int bottom = (int)((y0 > y1 ? y0 : y1) + reach) + 1;
    if (top < strip->top) top = strip->top;
    if (bottom > strip->bottom) bottom = strip->bottom;
    if (top >= bottom) return;
    int left = (int)((x0 < x1 ? x0 : x1) - reach);
    int right = (int)((x0 > x1 ? x0 : x1) + reach) + 1;
    if (left < 0) left = 0;
    if (right > strip->width) right = strip->width;

    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    float inv = len2 > 0 ? 1.0f / len2 : 0;
    float scale = 7.5f / radius;
    float inner = hole - 0.5f;
    float inner_scale = hole > 0 ? 7.5f / hole : 0;
    for (int y = top; y < bottom; ++y) {
        uint8_t* row = strip->coverage + (y - strip->top) * strip->width;
        float py = y + 0.5f - y0;
        for (int x = left; x < right; ++x) {
            float px = x + 0.5f - x0;
            float t = (px * dx + py * dy) * inv;
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            float u = px - t * dx, v = py - t * dy;
            float d2 = u * u + v * v;
            float alpha = (reach * reach - d2) * scale;
            if (hole > 0) {
                float inside = (d2 - inner * inner) * inner_scale;
                if (inside < alpha) alpha = inside;
            }
            if (alpha > row[x]) row[x] = alpha >= 15 ? 15 : (uint8_t)(alpha + 0.5f);
        }
    }
}

static void icon_trace(icon_strip_t* strip, const icon_step_t* steps) {
    const float scale = strip->width / 96.0f;
    float x = 0, y = 0;
    for (const icon_step_t* it = steps; it->op != PATH_END; ++it) {
        float end_x = it->x * scale, end_y = it->y * scale;
        if (it->op == PATH_RING || it->op == PATH_DOT) {
            float radius = it->a * scale, pen = it->op == PATH_RING ? strip->radius : 0;
            icon_stroke(strip, end_x, end_y, end_x, end_y, radius + pen, pen ? radius - pen : 0);
            continue;
        }
        if (it->op == PATH_QUAD) {
            float cx = it->a * scale, cy = it->b * scale;
            float start_x = x, start_y = y;
            int n = strip->width <= 48 ? 5 : strip->width <= 112 ? 8 : 12;
            float step = 1.0f / n;
            for (int j = 1; j < n; ++j) {
                float t = j * step, s = 1 - t;
                float px = s*s*start_x + 2*s*t*cx + t*t*end_x;
                float py = s*s*start_y + 2*s*t*cy + t*t*end_y;
                icon_stroke(strip, x, y, px, py, strip->radius, 0);
                x = px;
                y = py;
            }
        }
        if (it->op != PATH_MOVE) icon_stroke(strip, x, y, end_x, end_y, strip->radius, 0);
        x = end_x;
        y = end_y;
    }
}

void folio_gfx_icon(uint8_t* fb, EpdRect rect, folio_icon_t icon, uint8_t color) {
    folio_gfx_icon_on(fb, rect, icon, color, 0xf0);
}

void folio_gfx_icon_on(uint8_t* fb, EpdRect rect, folio_icon_t icon, uint8_t color, uint8_t background) {
    if (!fb || rect.width < 8 || rect.height < 8 || rect.width > 256 || rect.height > 256 ||
        rect.x < -1024 || rect.y < -1024 || rect.x > 32700 || rect.y > 32700 ||
        (unsigned)icon >= FOLIO_ICON_COUNT) return;
    int side = rect.width < rect.height ? rect.width : rect.height;
    int x0 = rect.x + (rect.width - side) / 2, y0 = rect.y + (rect.height - side) / 2;
    int w = epd_rotated_display_width(), h = epd_rotated_display_height();
    if (x0 >= w || y0 >= h || x0 + side <= 0 || y0 + side <= 0) return;
    bool mirror = icon == FOLIO_ICON_CHEVRON_RIGHT;
    const icon_step_t* steps = s_icons[mirror ? FOLIO_ICON_CHEVRON_LEFT : icon];
    if (!steps) return;
    icon_strip_t strip;
    strip.width = side;
    strip.radius = side * 0.03f + 0.175f;
    if (strip.radius < 0.55f) strip.radius = 0.55f;
    int stride = (int)sizeof(strip.coverage) / side;
    uint8_t gray[16];
    for (int i = 0; i < 16; ++i)
        gray[i] = (uint8_t)((((background >> 4) * (15 - i) + (color >> 4) * i + 7) / 15) << 4);
    for (int y = 0; y < side; y += stride) {
        strip.top = y;
        strip.bottom = y + stride < side ? y + stride : side;
        memset(strip.coverage, 0, (strip.bottom - y) * side);
        icon_trace(&strip, steps);
        for (int row = y; row < strip.bottom; ++row) {
            if (y0 + row < 0 || y0 + row >= h) continue;
            const uint8_t* ink = strip.coverage + (row - y) * side;
            for (int x = 0; x < side; ++x) {
                if (!ink[x]) continue;
                int col = x0 + (mirror ? side - 1 - x : x);
                if (col >= 0 && col < w) epd_draw_pixel(col, y0 + row, gray[ink[x]], fb);
            }
        }
    }
}
