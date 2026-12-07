#pragma once

#include <stdbool.h>
#include "epdiy.h"

static inline bool folio_page_turn_ripple(
    EpdiyHighlevelState* hl,
    const EpdWaveform* waveform,
    int temperature,
    bool reverse
) {
    (void)hl;
    (void)waveform;
    (void)temperature;
    (void)reverse;
    return false;
}
static inline int folio_page_turn_last_result(void) { return -1; }
static inline void folio_page_turn_release(void) {}
