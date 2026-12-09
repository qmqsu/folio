#pragma once

#include <stdbool.h>
#include "epdiy.h"
#include "folio_settings.h"

static unsigned mock_ripple_calls;
static bool mock_ripple_right_to_left;
static folio_turn_style_t mock_animation_style;

static inline bool folio_page_turn_animate(
    EpdiyHighlevelState* hl,
    const EpdWaveform* waveform,
    int temperature,
    folio_turn_style_t style,
    bool right_to_left
) {
    (void)hl;
    (void)waveform;
    (void)temperature;
    ++mock_ripple_calls;
    mock_ripple_right_to_left = right_to_left;
    mock_animation_style = style;
    return false;
}
static inline int folio_page_turn_last_result(void) { return -1; }
static inline void folio_page_turn_release(void) {}
