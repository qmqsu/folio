#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FOLIO_MOTION_NONE = -1,
    FOLIO_MOTION_PREVIOUS = 0,
    FOLIO_MOTION_NEXT = 1,
} folio_motion_event_t;

/* CPYOS HalTiltSensor's accelerometer-only gravity-rate state. */
typedef struct {
    int32_t last_sample_mg;
    int64_t last_sample_ms;
    int64_t last_tilt_ms;
    bool in_tilt;
} folio_motion_detector_t;

void folio_motion_reset(folio_motion_detector_t* detector);
void folio_motion_start(folio_motion_detector_t* detector, int64_t now_ms);
void folio_motion_drop_sample(folio_motion_detector_t* detector);
folio_motion_event_t folio_motion_update(
    folio_motion_detector_t* detector,
    int x_mg,
    int y_mg,
    int z_mg,
    int64_t now_ms
);
