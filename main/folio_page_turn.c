/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * Read Pico staggered page-turn engine ported from kiikoread
 * boards/pico/src/components/e0470_page_turn/e0470_page_turn.c (9a47dbd).
 * Eight GL16 bands, one-tick compact launch, one difference image, and one
 * epd_draw_base() scan per tick. No pixel phase is skipped.
 */

#include "folio_page_turn.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "e0470_epaper_waveform.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#define TURN_BANDS 8
#define TURN_BANDS_MAX 32
#define TURN_PHASE_CAP 45
#define TURN_LINE_MAX 2048
#define TURN_TICK_US 11090

static const char* TAG = "folio_turn";
static uint8_t (*s_lut)[1024];
static const uint8_t* s_lut_ptr[TURN_PHASE_CAP];
static int s_band0[TURN_BANDS_MAX];
static int s_band1[TURN_BANDS_MAX];
static int8_t s_band_phase[TURN_BANDS_MAX];
static int8_t s_line_phase[TURN_LINE_MAX] DRAM_ATTR;
static const EpdWaveformPhases* s_lut_src;
static int s_lut_n;
static int s_tick_us = TURN_TICK_US;
static int s_last_result;

typedef enum {
    TURN_LTR = 0,
    TURN_RTL,
    TURN_TTB,
    TURN_BTT,
} turn_dir_t;

int folio_page_turn_last_result(void) {
    return s_last_result;
}

void folio_page_turn_release(void) {
    heap_caps_free(s_lut);
    s_lut = NULL;
    s_lut_src = NULL;
    s_lut_n = 0;
}

static void clip_rect(EpdRect* r, int w, int h) {
    if (r->x < 0) {
        r->width += r->x;
        r->x = 0;
    }
    if (r->y < 0) {
        r->height += r->y;
        r->y = 0;
    }
    if (r->x + r->width > w) r->width = w - r->x;
    if (r->y + r->height > h) r->height = h - r->y;
}

static EpdRect rotate_to_fb(EpdRect rect) {
    const int pw = epd_width();
    const int ph = epd_height();
    const int lx0 = rect.x;
    const int ly0 = rect.y;
    const int lx1 = rect.x + rect.width - 1;
    const int ly1 = rect.y + rect.height - 1;
    int ax, ay, bx, by;

    switch (epd_get_rotation()) {
        case EPD_ROT_LANDSCAPE:
            ax = lx0; ay = ly0; bx = lx1; by = ly1;
            break;
        case EPD_ROT_PORTRAIT:
            ax = pw - ly0 - 1; ay = lx0;
            bx = pw - ly1 - 1; by = lx1;
            break;
        case EPD_ROT_INVERTED_LANDSCAPE:
            ax = pw - lx0 - 1; ay = ph - ly0 - 1;
            bx = pw - lx1 - 1; by = ph - ly1 - 1;
            break;
        default:
            ax = ly0; ay = ph - lx0 - 1;
            bx = ly1; by = ph - lx1 - 1;
            break;
    }

    const int x0 = ax < bx ? ax : bx;
    const int x1 = ax < bx ? bx : ax;
    const int y0 = ay < by ? ay : by;
    const int y1 = ay < by ? by : ay;
    return (EpdRect){ .x = x0, .y = y0, .width = x1 - x0 + 1, .height = y1 - y0 + 1 };
}

static void phys_to_logical(int px, int py, int* lx, int* ly) {
    const int pw = epd_width();
    const int ph = epd_height();
    switch (epd_get_rotation()) {
        case EPD_ROT_LANDSCAPE:
            *lx = px; *ly = py;
            break;
        case EPD_ROT_PORTRAIT:
            *lx = py; *ly = pw - px - 1;
            break;
        case EPD_ROT_INVERTED_LANDSCAPE:
            *lx = pw - px - 1; *ly = ph - py - 1;
            break;
        default:
            *lx = ph - py - 1; *ly = px;
            break;
    }
}

static bool dir_is_lr(turn_dir_t dir) {
    return dir == TURN_LTR || dir == TURN_RTL;
}

static bool dir_is_reverse(turn_dir_t dir) {
    return dir == TURN_RTL || dir == TURN_BTT;
}

static bool uses_line_phase(turn_dir_t dir) {
    const bool lr = dir_is_lr(dir);
    switch (epd_get_rotation()) {
        case EPD_ROT_LANDSCAPE:
        case EPD_ROT_INVERTED_LANDSCAPE:
            return !lr;
        default:
            return lr;
    }
}

static int band_of(int coord, int origin, int span, int bands, bool reverse) {
    int band = (coord - origin) * bands / span;
    if (band < 0) band = 0;
    if (band >= bands) band = bands - 1;
    return reverse ? bands - 1 - band : band;
}

static void assign_bands(
    int* b0, int* b1, int bands, int from, int to, int step,
    bool along_x, int origin, int span, bool lr, bool reverse
) {
    for (int i = 0; i < bands; ++i) b0[i] = b1[i] = 0;
    int cur = -1;
    int run = from;
    for (int p = from; p < to; p += step) {
        int lx, ly;
        if (along_x) phys_to_logical(p, 0, &lx, &ly);
        else phys_to_logical(0, p, &lx, &ly);
        const int coord = lr ? lx : ly;
        const int band = band_of(coord, origin, span, bands, reverse);
        if (band != cur) {
            if (cur >= 0) {
                b0[cur] = run;
                b1[cur] = p;
            }
            cur = band;
            run = p;
        }
    }
    if (cur >= 0) {
        b0[cur] = run;
        b1[cur] = to;
    }
}

static bool build_luts(const EpdWaveformPhases* gl) {
    if (!s_lut) {
        s_lut = heap_caps_aligned_alloc(
            16, sizeof(uint8_t[TURN_PHASE_CAP][1024]), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (!s_lut) return false;
    }
    if (s_lut_src == gl && s_lut_n == gl->phases) return true;
    const int n = gl->phases < TURN_PHASE_CAP ? gl->phases : TURN_PHASE_CAP;
    for (int phase = 0; phase < n; ++phase) {
        epd_build_1ppB_lut_1k(s_lut[phase], gl, phase);
        s_lut_ptr[phase] = s_lut[phase];
    }
    s_lut_src = gl;
    s_lut_n = gl->phases;
    return true;
}

static void copy_front_to_back(EpdiyHighlevelState* hl, EpdRect phys) {
    const int w = epd_width();
    const int h = epd_height();
    clip_rect(&phys, w, h);
    if (phys.width <= 0 || phys.height <= 0) return;

    for (int y = phys.y; y < phys.y + phys.height; ++y) {
        uint8_t* src = hl->front_fb + y * w / 2;
        uint8_t* dst = hl->back_fb + y * w / 2;
        int x = phys.x;
        int x_last = phys.x + phys.width - 1;
        if (x & 1) {
            dst[x / 2] = (uint8_t)((src[x / 2] & 0xF0) | (dst[x / 2] & 0x0F));
            ++x;
        }
        if ((x_last & 1) == 0) {
            dst[x_last / 2] = (uint8_t)((src[x_last / 2] & 0x0F) | (dst[x_last / 2] & 0xF0));
            --x_last;
        }
        if (x_last >= x) memcpy(dst + x / 2, src + x / 2, (size_t)((x_last - x + 1) / 2));
    }
}

static enum EpdDrawError page_turn_run(
    EpdiyHighlevelState* hl, EpdRect area, turn_dir_t dir,
    const EpdWaveform* waveform, unsigned band_count, bool compact
) {
    if (hl == NULL || hl->front_fb == NULL || hl->back_fb == NULL ||
        hl->difference_fb == NULL || hl->dirty_lines == NULL || hl->dirty_columns == NULL) {
        return EPD_DRAW_NO_PHASES_AVAILABLE;
    }
    if (band_count < (compact ? 1u : 2u) || band_count > TURN_BANDS_MAX) {
        return EPD_DRAW_INVALID_CROP;
    }
    if (dir > TURN_BTT) dir = TURN_RTL;

    const EpdWaveformPhases* gl = e0470_waveform_phases(waveform, MODE_GL16);
    if (gl == NULL || gl->luts == NULL || gl->phases <= 0 ||
        gl->phases > TURN_PHASE_CAP || gl->phase_times) {
        return EPD_DRAW_NO_PHASES_AVAILABLE;
    }

    const int bands = (int)band_count;
    const int nphase = gl->phases;
    const int launch_step = compact ? 1 : (nphase + bands - 2) / (bands - 1);
    const int ticks = (bands - 1) * launch_step + nphase;
    const int fb_w = epd_width();
    const int fb_h = epd_height();
    if (fb_h > TURN_LINE_MAX) return EPD_DRAW_INVALID_CROP;

    EpdRect phys = rotate_to_fb(area);
    clip_rect(&phys, fb_w, fb_h);
    if (phys.width <= 0 || phys.height <= 0) return EPD_DRAW_SUCCESS;

    const int y0 = phys.y;
    const int y1 = phys.y + phys.height;
    const bool lr = dir_is_lr(dir);
    const bool reverse = dir_is_reverse(dir);
    const bool line_ph = uses_line_phase(dir);
    const int origin = lr ? area.x : area.y;
    const int span = lr ? (area.width > 0 ? area.width : 1) : (area.height > 0 ? area.height : 1);

    if (line_ph) {
        assign_bands(s_band0, s_band1, bands, y0, y1, 1, false, origin, span, lr, reverse);
    } else {
        const int x_lo = (phys.x + 15) & ~15;
        const int x_hi = (phys.x + phys.width) & ~15;
        assign_bands(s_band0, s_band1, bands, x_lo, x_hi, 16, true, origin, span, lr, reverse);
    }
    int assigned = 0;
    for (int band = 0; band < bands; ++band) assigned += s_band0[band] < s_band1[band];
    if (assigned != bands) return EPD_DRAW_INVALID_CROP;
    if (!build_luts(gl)) return EPD_DRAW_NO_PHASES_AVAILABLE;

    const int64_t t_all = esp_timer_get_time();
    const int64_t t_gen = esp_timer_get_time();
    epd_difference_image_cropped(
        hl->front_fb, hl->back_fb, phys, hl->difference_fb, hl->dirty_lines, hl->dirty_columns
    );
    const int64_t gen_us = esp_timer_get_time() - t_gen;

    int64_t draw_us = 0;
    enum EpdDrawError err = EPD_DRAW_SUCCESS;
    for (int tick = 0; tick < ticks; ++tick) {
        const int64_t t_tick = esp_timer_get_time();
        memset(hl->dirty_lines, 0, sizeof(bool) * (size_t)fb_h);
        memset(hl->dirty_columns, 0, (size_t)fb_w / 2);
        memset(s_band_phase, -1, (size_t)bands);
        if (line_ph) memset(s_line_phase, -1, (size_t)fb_h);

        bool any = false;
        for (int band = 0; band < bands; ++band) {
            const int phase = tick - band * launch_step;
            if (phase < 0 || phase >= nphase) continue;
            const int a = s_band0[band];
            const int b = s_band1[band];
            if (a >= b) continue;
            s_band_phase[band] = (int8_t)phase;
            if (line_ph) {
                memset(hl->dirty_lines + a, 1, (size_t)(b - a));
                memset(s_line_phase + a, (int)(int8_t)phase, (size_t)(b - a));
            } else {
                memset(hl->dirty_columns + a / 2, 0xFF, (size_t)((b - a) / 2));
            }
            any = true;
        }
        if (!any) continue;

        if (line_ph) {
            const int end = phys.x + phys.width;
            const int first_pair = (phys.x + 1) / 2;
            const int end_pair = end / 2;
            if (end_pair > first_pair) {
                memset(hl->dirty_columns + first_pair, 0xff, (size_t)(end_pair - first_pair));
            }
            if (phys.x & 1) hl->dirty_columns[phys.x / 2] |= 0xf0;
            if (end & 1) hl->dirty_columns[end / 2] |= 0x0f;
            epd_set_line_phase_luts(s_lut_ptr, s_line_phase);
        } else {
            memset(hl->dirty_lines + y0, 1, (size_t)(y1 - y0));
            epd_set_col_phase_luts(s_lut_ptr, s_band0, s_band1, s_band_phase, bands);
        }

        const int64_t t_draw = esp_timer_get_time();
        err = epd_draw_base(
            epd_full_screen(), hl->difference_fb, epd_full_screen(),
            MODE_PACKING_1PPB_DIFFERENCE | MODE_DU, 25,
            hl->dirty_lines, hl->dirty_columns, &E0470_APPLY_WAVEFORM
        );
        epd_clear_phase_luts();
        draw_us += esp_timer_get_time() - t_draw;
        if (err != EPD_DRAW_SUCCESS) break;
        const int64_t used = esp_timer_get_time() - t_tick;
        if (s_tick_us > 0 && used < s_tick_us) esp_rom_delay_us((uint32_t)(s_tick_us - used));
    }

    if (err == EPD_DRAW_SUCCESS) copy_front_to_back(hl, phys);
    ESP_LOGI(TAG, "dir=%d ticks=%d gen=%d ms draw=%d ms wall=%d ms err=%d",
        (int)dir, ticks, (int)(gen_us / 1000), (int)(draw_us / 1000),
        (int)((esp_timer_get_time() - t_all) / 1000), (int)err);
    return err;
}

bool folio_page_turn_ripple(
    EpdiyHighlevelState* hl,
    const EpdWaveform* waveform,
    int temperature,
    bool reverse
) {
    (void)temperature;
    if (waveform == NULL || epd_get_rotation() != EPD_ROT_INVERTED_PORTRAIT) {
        s_last_result = -1;
        return false;
    }
    // Page-turn areas use the same logical coordinates as the reader. The
    // reference rotation helper maps this logical portrait rectangle to the
    // physical 1216 x 684 framebuffer.
    const EpdRect logical_area = { .x = 0, .y = 0, .width = epd_height(), .height = epd_width() };
    epd_poweron();
    const enum EpdDrawError error = page_turn_run(
        hl, logical_area, reverse ? TURN_RTL : TURN_LTR, waveform, TURN_BANDS, true
    );
    epd_poweroff();
    s_last_result = error == EPD_DRAW_SUCCESS ? 1 : (int)error;
    return error == EPD_DRAW_SUCCESS;
}
