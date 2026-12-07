#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "e0470_epaper_waveform.h"
#include "../../main/folio_page_turn.h"

#define PHYS_W 1216
#define PHYS_H 684
#define FB_BYTES (PHYS_W / 2 * PHYS_H)
#define DIFF_BYTES (PHYS_W * PHYS_H)
#define TEST_PHASES 12
#define TEST_TICKS (TEST_PHASES + 7)

static int rotation = EPD_ROT_INVERTED_PORTRAIT;
static uint8_t waveform_lut_data;
static EpdWaveformPhases test_phases = { TEST_PHASES, &waveform_lut_data, NULL };
const EpdWaveform E0470_APPLY_WAVEFORM = { 0 };
static const int8_t* staged_line_phase;
static bool current_reverse;
static int draw_calls, difference_calls, line_phase_calls, clear_calls;
static int poweron_calls, poweroff_calls, lut_builds;
static int fail_draw_tick = -1;
static int64_t fake_time_us;

int epd_get_rotation(void) { return rotation; }
void epd_poweron(void) { ++poweron_calls; }
void epd_poweroff(void) { ++poweroff_calls; }
int64_t esp_timer_get_time(void) { fake_time_us += 1000; return fake_time_us; }

const EpdWaveformPhases* e0470_waveform_phases(const EpdWaveform* waveform, int mode) {
    assert(waveform != NULL && mode == MODE_GL16);
    return &test_phases;
}

void epd_build_1ppB_lut_1k(uint8_t* lut, const EpdWaveformPhases* phases, int frame) {
    assert(phases == &test_phases && frame >= 0 && frame < phases->phases);
    ++lut_builds;
    memset(lut, frame, 1024);
}

EpdRect epd_difference_image_cropped(const uint8_t* to, const uint8_t* from, EpdRect crop_to,
    uint8_t* interlaced, bool* dirty_lines, uint8_t* col_dirtyness) {
    (void)to; (void)from; (void)dirty_lines; (void)col_dirtyness;
    assert(crop_to.x == 0 && crop_to.y == 0 && crop_to.width == PHYS_W && crop_to.height == PHYS_H);
    ++difference_calls;
    memset(interlaced, 0x42, DIFF_BYTES);
    return crop_to;
}

void epd_set_line_phase_luts(const uint8_t* const* phase_luts, const int8_t* line_phase) {
    assert(phase_luts && line_phase);
    ++line_phase_calls;
    staged_line_phase = line_phase;
    for (int phase = 0; phase < TEST_PHASES; ++phase) assert(phase_luts[phase][0] == phase);
}

void epd_set_col_phase_luts(const uint8_t* const* phase_luts, const int* x0, const int* x1,
                            const int8_t* phase, int band_count) {
    (void)phase_luts; (void)x0; (void)x1; (void)phase; (void)band_count;
    assert(false && "inverted portrait left/right turns must use physical line phases");
}

void epd_clear_phase_luts(void) {
    ++clear_calls;
    staged_line_phase = NULL;
}

enum EpdDrawError epd_draw_base(EpdRect area, const uint8_t* data, EpdRect crop_to,
    enum EpdDrawMode mode, int temperature, const bool* drawn_lines,
    const uint8_t* drawn_columns, const EpdWaveform* waveform) {
    assert(area.x == 0 && area.y == 0 && area.width == PHYS_W && area.height == PHYS_H);
    assert(crop_to.x == 0 && crop_to.y == 0 && crop_to.width == PHYS_W && crop_to.height == PHYS_H);
    assert(data && mode == (MODE_PACKING_1PPB_DIFFERENCE | MODE_DU));
    assert(temperature == 25 && waveform == &E0470_APPLY_WAVEFORM);
    assert(staged_line_phase && drawn_lines && drawn_columns);
    assert(draw_calls < TEST_TICKS);

    for (int y = 0; y < PHYS_H; ++y) {
        const int logical_x = PHYS_H - y - 1;
        int band = logical_x * 8 / PHYS_H;
        if (current_reverse) band = 7 - band;
        const int phase = draw_calls - band;
        const int expected = phase >= 0 && phase < TEST_PHASES ? phase : -1;
        if (staged_line_phase[y] != expected || drawn_lines[y] != (expected >= 0)) {
            fprintf(stderr, "tick=%d row=%d band=%d phase=%d expected=%d\n",
                draw_calls, y, band, staged_line_phase[y], expected);
            assert(false);
        }
    }
    for (int i = 0; i < PHYS_W / 2; ++i) assert(drawn_columns[i] == 0xFF);

    ++draw_calls;
    if (fail_draw_tick >= 0 && draw_calls - 1 == fail_draw_tick) return (enum EpdDrawError)1;
    return EPD_DRAW_SUCCESS;
}

static void reset_calls(void) {
    draw_calls = difference_calls = line_phase_calls = clear_calls = 0;
    poweron_calls = poweroff_calls = 0;
    staged_line_phase = NULL;
    fail_draw_tick = -1;
}

static void exercise_turn(EpdiyHighlevelState* state, const EpdWaveform* waveform,
                          bool reverse, bool fail) {
    memset(state->front_fb, 0xF0, FB_BYTES);
    memset(state->back_fb, 0xA0, FB_BYTES);
    reset_calls();
    current_reverse = reverse;
    if (fail) fail_draw_tick = 5;

    const bool result = folio_page_turn_ripple(state, waveform, 23, reverse);
    assert(result == !fail);
    assert(difference_calls == 1);
    assert(poweron_calls == 1 && poweroff_calls == 1);
    assert(line_phase_calls == (fail ? 6 : TEST_TICKS));
    assert(draw_calls == (fail ? 6 : TEST_TICKS));
    assert(clear_calls == draw_calls);
    for (size_t i = 0; i < FB_BYTES; ++i) assert(state->back_fb[i] == (fail ? 0xA0 : 0xF0));
}

int main(void) {
    uint8_t* front = malloc(FB_BYTES);
    uint8_t* back = malloc(FB_BYTES);
    uint8_t* difference = malloc(DIFF_BYTES);
    bool* dirty_lines = malloc(PHYS_H * sizeof(bool));
    uint8_t* dirty_columns = malloc(PHYS_W / 2);
    assert(front && back && difference && dirty_lines && dirty_columns);
    EpdWaveform waveform = { 0 };
    EpdiyHighlevelState state = {
        .front_fb = front, .back_fb = back, .difference_fb = difference,
        .dirty_lines = dirty_lines, .dirty_columns = dirty_columns, .waveform = &waveform,
    };

    exercise_turn(&state, &waveform, false, false);
    assert(lut_builds == TEST_PHASES); // cached for subsequent turns, as in kiikoread
    exercise_turn(&state, &waveform, true, false);
    assert(lut_builds == TEST_PHASES);
    exercise_turn(&state, &waveform, false, true);

    reset_calls();
    rotation = EPD_ROT_LANDSCAPE;
    assert(!folio_page_turn_ripple(&state, &waveform, 23, false) && draw_calls == 0);
    rotation = EPD_ROT_INVERTED_PORTRAIT;
    assert(!folio_page_turn_ripple(&state, NULL, 23, false) && draw_calls == 0);
    test_phases.phases = 0;
    assert(!folio_page_turn_ripple(&state, &waveform, 23, false) && draw_calls == 0);
    test_phases.phases = 46;
    assert(!folio_page_turn_ripple(&state, &waveform, 23, false) && draw_calls == 0);
    test_phases.phases = TEST_PHASES;
    test_phases.phase_times = (int*)1;
    assert(!folio_page_turn_ripple(&state, &waveform, 23, false) && draw_calls == 0);
    test_phases.phase_times = NULL;
    test_phases.luts = NULL;
    assert(!folio_page_turn_ripple(&state, &waveform, 23, false) && draw_calls == 0);

    folio_page_turn_release();
    free(front); free(back); free(difference); free(dirty_lines); free(dirty_columns);
    puts("kiikoread page-turn: per-tick scans, all line phases, both directions, cache and failure fallback passed");
    return 0;
}
