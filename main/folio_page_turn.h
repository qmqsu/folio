#pragma once

#include <stdbool.h>

#include "epd_highlevel.h"
#include "epd_waveform.h"

// Returns true when the complete new page reached the panel. A false result
// leaves a valid framebuffer so the caller can finish with an ordinary update.
bool folio_page_turn_ripple(
    EpdiyHighlevelState* hl,
    const EpdWaveform* waveform,
    int temperature,
    bool reverse
);

// Diagnostic result of the latest attempt: 1 success, negative setup failure,
// or a positive EpdDrawError from the panel scan.
int folio_page_turn_last_result(void);
void folio_page_turn_release(void);
