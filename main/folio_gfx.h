#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "epdiy.h"

void folio_gfx_text(uint8_t* fb, int x, int y, int scale, const char* text, uint8_t color);
void folio_gfx_rule(uint8_t* fb, int x, int y, int width, uint8_t color);
void folio_gfx_outline(uint8_t* fb, EpdRect rect, uint8_t color);
// Fill a clipped rectangle in logical display coordinates.
void folio_gfx_fill_rect(uint8_t* fb, EpdRect rect, uint8_t color);
// Composite an upright gray4/alpha4 canvas onto the rotated reading page.
bool folio_gfx_blend_overlay(uint8_t* fb, const uint8_t* pixels, unsigned sw, unsigned sh,
                             enum EpdRotation rotation);

// Integer rounded rectangles. Radius is clamped to [0, min(width,height)/2].
// Stroke thickness is inward; a stroke consuming the interior becomes a fill.
// Empty rectangles / nonpositive thickness do nothing; drawing stays in rect.
void folio_gfx_fill_round_rect(uint8_t* fb, EpdRect rect, int radius, uint8_t color);
void folio_gfx_round_rect(uint8_t* fb, EpdRect rect, int radius,
                          uint8_t color, int thickness);

// Centered 24-unit monoline icons. Edge shades assume a white paper surface.
// Pixels outside the strokes are untouched. Keep touch targets independent.
typedef enum {
    FOLIO_ICON_BACK,
    FOLIO_ICON_CHEVRON_LEFT,
    FOLIO_ICON_CHEVRON_RIGHT,
    FOLIO_ICON_GRID,
    FOLIO_ICON_LIST,
    FOLIO_ICON_BOOK,
    FOLIO_ICON_BOOKMARK,
    FOLIO_ICON_TYPE,
    FOLIO_ICON_SETTINGS,
    FOLIO_ICON_REFRESH,
    FOLIO_ICON_POWER,
    FOLIO_ICON_LOCK,
    FOLIO_ICON_CHECK,
    FOLIO_ICON_PLUS,
    FOLIO_ICON_MINUS,
    FOLIO_ICON_CLOSE,
    FOLIO_ICON_HOME,
    FOLIO_ICON_WIFI,
    FOLIO_ICON_SYNC,
    FOLIO_ICON_BOOKMARK_ADD,
    FOLIO_ICON_BOOKMARK_REMOVE,
    FOLIO_ICON_SEARCH,
    FOLIO_ICON_FOLDER,
    FOLIO_ICON_FILE,
    FOLIO_ICON_TRASH,
    FOLIO_ICON_WARNING,
    FOLIO_ICON_IMAGE,
    FOLIO_ICON_ACCOUNT,
    FOLIO_ICON_DISPLAY,
    FOLIO_ICON_LAYOUT,
    FOLIO_ICON_SHELF,
    FOLIO_ICON_HOURGLASS,
    FOLIO_ICON_CLOCK,
    FOLIO_ICON_CARD,
    FOLIO_ICON_UPGRADE,
    FOLIO_ICON_COVER,
    FOLIO_ICON_TEXT_PAGE,
    FOLIO_ICON_OVERLAY,
    FOLIO_ICON_SPLIT_LR,
    FOLIO_ICON_SPLIT_TB,
    FOLIO_ICON_COUNT,
} folio_icon_t;

void folio_gfx_line(uint8_t* fb, int x1, int y1, int x2, int y2,
                    uint8_t color, int thickness);
void folio_gfx_circle(uint8_t* fb, int x, int y, int radius,
                      uint8_t color, int thickness);
void folio_gfx_icon(uint8_t* fb, EpdRect rect, folio_icon_t icon, uint8_t color);
// Use the actual solid background when drawing on a tinted surface.
void folio_gfx_icon_on(uint8_t* fb, EpdRect rect, folio_icon_t icon, uint8_t color, uint8_t background);
