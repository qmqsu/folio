// SPDX-License-Identifier: Apache-2.0
// Accelerometer path ported from CPYOS HalTiltSensor.cpp (commit 86ef6dc).

#include "folio_motion.h"

#include <stddef.h>
#include <string.h>

#define MOTION_RATE_THRESHOLD_MG_S 4710
#define MOTION_NEUTRAL_RATE_MG_S 870
#define MOTION_COOLDOWN_MS 600

static int64_t absolute64(int64_t value) {
    return value < 0 ? -value : value;
}

void folio_motion_reset(folio_motion_detector_t* detector) {
    if (detector != NULL) memset(detector, 0, sizeof(*detector));
}

void folio_motion_start(folio_motion_detector_t* detector, int64_t now_ms) {
    folio_motion_reset(detector);
    if (detector != NULL) detector->last_tilt_ms = now_ms;
}

void folio_motion_drop_sample(folio_motion_detector_t* detector) {
    if (detector != NULL) detector->last_sample_ms = 0;
}

folio_motion_event_t folio_motion_update(
    folio_motion_detector_t* detector,
    int x_mg,
    int y_mg,
    int z_mg,
    int64_t now_ms
) {
    (void)y_mg;
    (void)z_mg;
    if (detector == NULL) return FOLIO_MOTION_NONE;

    // Read Pico uses the raw SC7A20H X axis. CPYOS negates the gravity
    // component so a decreasing X reading is the forward/next gesture.
    const int32_t sample = -x_mg;
    if (detector->last_sample_ms == 0) {
        detector->last_sample_mg = sample;
        detector->last_sample_ms = now_ms;
        return FOLIO_MOTION_NONE;
    }

    const int64_t elapsed_ms = now_ms - detector->last_sample_ms;
    if (elapsed_ms <= 0) return FOLIO_MOTION_NONE;
    const int64_t rate = ((int64_t)sample - detector->last_sample_mg) * 1000 / elapsed_ms;
    detector->last_sample_mg = sample;
    detector->last_sample_ms = now_ms;

    if (detector->in_tilt) {
        if (absolute64(rate) < MOTION_NEUTRAL_RATE_MG_S) detector->in_tilt = false;
        return FOLIO_MOTION_NONE;
    }
    if (now_ms - detector->last_tilt_ms < MOTION_COOLDOWN_MS) return FOLIO_MOTION_NONE;

    folio_motion_event_t event = FOLIO_MOTION_NONE;
    if (rate > MOTION_RATE_THRESHOLD_MG_S) event = FOLIO_MOTION_NEXT;
    else if (rate < -MOTION_RATE_THRESHOLD_MG_S) event = FOLIO_MOTION_PREVIOUS;
    if (event != FOLIO_MOTION_NONE) {
        detector->in_tilt = true;
        detector->last_tilt_ms = now_ms;
    }
    return event;
}
