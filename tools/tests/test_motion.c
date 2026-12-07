#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../../main/folio_motion.h"

static folio_motion_event_t sample(
    folio_motion_detector_t* detector,
    int64_t now_ms,
    int x_mg
) {
    return folio_motion_update(detector, x_mg, 0, -1000, now_ms);
}

static void test_first_sample_only_establishes_baseline(void) {
    folio_motion_detector_t detector;
    folio_motion_start(&detector, 0);
    assert(sample(&detector, 300, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 540, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 620, 500) == FOLIO_MOTION_NEXT);
}

static void test_one_flick_emits_once_until_neutral(void) {
    folio_motion_detector_t detector;
    folio_motion_start(&detector, 0);
    assert(sample(&detector, 300, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 540, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 620, 500) == FOLIO_MOTION_NEXT);
    assert(sample(&detector, 700, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 780, 1000) == FOLIO_MOTION_NONE);
    assert(!detector.in_tilt);
    assert(sample(&detector, 1240, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 1320, 500) == FOLIO_MOTION_NEXT);
}

static void test_reverse_flick_and_cooldown(void) {
    folio_motion_detector_t detector;
    folio_motion_start(&detector, 0);
    assert(sample(&detector, 300, 0) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 380, 500) == FOLIO_MOTION_NONE); // wake cooldown
    assert(sample(&detector, 540, 500) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 620, 1000) == FOLIO_MOTION_PREVIOUS);
    assert(sample(&detector, 700, 500) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 780, 500) == FOLIO_MOTION_NONE);
}

static void test_slow_tilt_does_not_trigger(void) {
    folio_motion_detector_t detector;
    folio_motion_start(&detector, 0);
    assert(sample(&detector, 300, 0) == FOLIO_MOTION_NONE);
    for (int i = 1; i <= 40; ++i) {
        assert(sample(&detector, 300 + i * 80, i * 10) == FOLIO_MOTION_NONE);
    }
}

static void test_dropped_sample_rebuilds_baseline(void) {
    folio_motion_detector_t detector;
    folio_motion_start(&detector, 0);
    assert(sample(&detector, 300, 0) == FOLIO_MOTION_NONE);
    folio_motion_drop_sample(&detector);
    assert(sample(&detector, 540, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 620, 500) == FOLIO_MOTION_NEXT);
}

static void test_restart_clears_old_pose_and_events(void) {
    folio_motion_detector_t detector;
    folio_motion_start(&detector, 0);
    assert(sample(&detector, 300, 0) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 540, 0) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 620, -500) == FOLIO_MOTION_NEXT);
    folio_motion_start(&detector, 1000);
    assert(sample(&detector, 1300, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 1540, 1000) == FOLIO_MOTION_NONE);
    assert(sample(&detector, 1620, 500) == FOLIO_MOTION_NEXT);
}

int main(void) {
    test_first_sample_only_establishes_baseline();
    test_one_flick_emits_once_until_neutral();
    test_reverse_flick_and_cooldown();
    test_slow_tilt_does_not_trigger();
    test_dropped_sample_rebuilds_baseline();
    test_restart_clears_old_pose_and_events();
    puts("CPYOS gravity-rate motion tests passed");
    return 0;
}
