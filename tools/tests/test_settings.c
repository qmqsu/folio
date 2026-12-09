#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvs.h"

static unsigned char persisted[1024], pending[1024];
static size_t persisted_size, pending_size;
static unsigned char fit_blob[64],fit_pending[64];
static size_t fit_size,fit_pending_size;
static bool fit_write;
static int init_failure, commit_failure, open_failure, set_failure;
esp_err_t nvs_flash_init(void) { return init_failure; }
esp_err_t nvs_open(const char* name, int mode, nvs_handle_t* handle) {
    assert(strcmp(name, "folio") == 0);
    if (open_failure) return open_failure;
    if (mode == NVS_READONLY && !persisted_size && !fit_size) return ESP_ERR_NVS_NOT_FOUND;
    *handle = 1;
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* value, size_t* size) {
    if(!strcmp(key,"rtc_fit_v1")){
        assert(handle==1);
        if(!fit_size)return ESP_ERR_NVS_NOT_FOUND;
        if(*size<fit_size)return 2;
        memcpy(value,fit_blob,fit_size);*size=fit_size;return ESP_OK;
    }
    assert(handle == 1 && strcmp(key, "settings_v2") == 0);
    if (!persisted_size) return ESP_ERR_NVS_NOT_FOUND;
    if (*size < persisted_size) return 2;
    memcpy(value, persisted, persisted_size); *size = persisted_size;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* value, size_t size) {
    fit_write=!strcmp(key,"rtc_fit_v1");
    if(fit_write){
        assert(handle==1 && size<=sizeof(fit_pending));
        if(set_failure)return set_failure;
        memcpy(fit_pending,value,size);fit_pending_size=size;return ESP_OK;
    }
    assert(handle == 1 && strcmp(key, "settings_v2") == 0 && size <= sizeof(pending));
    if (set_failure) return set_failure;
    memcpy(pending, value, size); pending_size = size;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t handle) {
    assert(handle == 1);
    if (commit_failure) return commit_failure;
    if(fit_write){memcpy(fit_blob,fit_pending,fit_pending_size);fit_size=fit_pending_size;return ESP_OK;}
    memcpy(persisted, pending, pending_size); persisted_size = pending_size;
    return ESP_OK;
}
void nvs_close(nvs_handle_t handle) { assert(handle == 1); }

#include "../../main/folio_settings.c"

static void test_clock_fit_storage(void) {
    folio_settings_t settings;
    assert(folio_settings_load(&settings));
    folio_rtc_fit_t fit={0},saved={7,1796800000,1,3600,5000};
    assert(folio_clock_load_fit(&fit) && !fit.epoch);
    assert(folio_clock_save_fit(&saved) && folio_clock_load_fit(&fit));
    assert(!memcmp(&fit,&saved,sizeof(fit)));
    commit_failure=2;fit.epoch++;assert(!folio_clock_save_fit(&fit));
    commit_failure=0;assert(folio_clock_load_fit(&fit) && fit.epoch==saved.epoch);
    fit.rate_ppm=30001;assert(folio_clock_save_fit(&fit));
    assert(folio_clock_load_fit(&fit) && !fit.epoch);
    fit_size=1;assert(!folio_clock_load_fit(&fit) && !fit.epoch);
    fit_size=fit_pending_size=0;fit_write=false;
}

static void test_v2_compatibility(void) {
    // The 0.3 record had two reserved bytes after library_list. Construct that
    // exact layout instead of serializing today's struct through the new API.
    typedef struct {
        uint16_t font_size, margin, line_gap, paragraph_gap, refresh_every, idle_minutes;
        int16_t timezone_minutes;
        uint8_t justify, auto_resume, keep_page_on_lock, library_list, reserved[2];
        char font_path[256];
    } old_settings_t;
    typedef struct { uint32_t magic, version; old_settings_t settings; uint32_t checksum; } old_record_t;
    _Static_assert(sizeof(old_settings_t) == offsetof(folio_settings_t, footer_hidden), "preserve v2 prefix for migration");
    _Static_assert(offsetof(old_settings_t, font_path) == offsetof(folio_settings_t, font_path), "preserve paths");
    _Static_assert(sizeof(old_record_t) == 288 && offsetof(old_record_t, checksum) == 284, "frozen v2 wire layout");
    old_record_t old = {.magic = SETTINGS_MAGIC, .version = 2,
        .settings = {.font_size = 44, .margin = 48, .line_gap = 12, .paragraph_gap = 16,
            .refresh_every = 8, .idle_minutes = 5, .timezone_minutes = 480,
            .justify = 1, .auto_resume = 1, .library_list = 1}};
    strcpy(old.settings.font_path, "/sdcard/fonts/existing.ttf");
    old.settings.reserved[1]=0x30; // 12-hour + legacy chapter page mode
    old.checksum = 0x05efea34u; // Frozen little-endian v2 fixture, independently FNV-1a checked.
    assert(checksum(&old, offsetof(old_record_t, checksum)) == old.checksum);
    memcpy(persisted, &old, sizeof(old)); persisted_size = sizeof(old);
    folio_settings_t loaded;
    assert(folio_settings_load(&loaded));
    assert(loaded.font_size == 44 && loaded.auto_resume == 1 && loaded.library_list == 1 && loaded.home_chart == 0);
    assert(strcmp(loaded.font_path, old.settings.font_path) == 0);
    assert(FOLIO_CLOCK_12H(&loaded) && loaded.progress_chapter && !FOLIO_READER_FOOTER(&loaded));
    old_settings_t expected = old.settings;
    expected.reserved[1] &= (uint8_t)~0x60u;
    assert(memcmp(&loaded, &expected, sizeof(expected)) == 0);
    assert(!loaded.footer_hidden && !loaded.underline);
    assert(!loaded.auto_shutdown_enabled && loaded.auto_shutdown_minutes == 30);
    loaded.home_chart = 1; assert(folio_settings_save(&loaded));
    assert(folio_settings_load(&loaded) && loaded.home_chart == 1 && loaded.auto_resume == 1);
    loaded.home_chart = 2; assert(!folio_settings_save(&loaded));
    assert(folio_settings_load(&loaded) && loaded.home_chart == 1);
    persisted_size = pending_size = 0;
}

static void test_v3_compatibility(void) {
    // Exact released v3 layout, deliberately independent of folio_settings_t.
    typedef struct {
        uint16_t font_size, margin, line_gap, paragraph_gap, refresh_every, idle_minutes;
        int16_t timezone_minutes;
        uint8_t justify, auto_resume, keep_page_on_lock, library_list, home_chart, reserved[1];
        char font_path[256];
        uint8_t footer_hidden, progress_chapter, underline, underline_shade;
    } legacy_settings_t;
    typedef struct { uint32_t magic, version; legacy_settings_t settings; uint32_t checksum; } legacy_record_t;
    _Static_assert(sizeof(legacy_settings_t) == 280, "frozen v3 settings size");
    _Static_assert(sizeof(legacy_record_t) == 292 && offsetof(legacy_record_t, checksum) == 288, "frozen v3 checksum alignment");
    legacy_record_t old = {.magic = 0x32534c46u, .version = 3,
        .settings = {.font_size = 42, .margin = 56, .line_gap = 14, .paragraph_gap = 18,
            .refresh_every = 12, .idle_minutes = 30, .timezone_minutes = -300, .justify = 1,
            .auto_resume = 1, .keep_page_on_lock = 9, .library_list = 1, .home_chart = 1,
            .reserved = {0x5b}, .font_path = "/sdcard/fonts/legacy-v3.ttf", .footer_hidden = 1,
            .progress_chapter = 1, .underline = 2, .underline_shade = 2}, .checksum = 0xdd0679e4u};
    assert(checksum(&old, offsetof(legacy_record_t, checksum)) == old.checksum);
    memcpy(persisted, &old, sizeof(old)); persisted_size = sizeof(old);
    folio_settings_t loaded;
    assert(folio_settings_load(&loaded));
    assert(memcmp(&loaded, &old.settings, sizeof(old.settings)) == 0);
    assert(!loaded.auto_shutdown_enabled && loaded.auto_shutdown_minutes == 30);
    assert(folio_settings_save(&loaded));
    assert(persisted_size == sizeof(settings_record_t) && persisted[4] == 7);
    assert(folio_settings_load(&loaded) && memcmp(&loaded, &old.settings, sizeof(old.settings)) == 0);
    // Damaged or shortened legacy blobs must not silently import, or erase NVS.
    for (unsigned version = 2; version <= 3; ++version) {
        memcpy(persisted, &old, sizeof(old));
        persisted[4] = (unsigned char)version;
        persisted_size = version == 2 ? 288 : 292;
        persisted[28] ^= 0x40;
        assert(!folio_settings_load(&loaded));
        assert(loaded.font_size == 38 && !loaded.auto_shutdown_enabled && loaded.auto_shutdown_minutes == 30);
        assert(persisted_size == (version == 2 ? 288u : 292u));
        --persisted_size; assert(!folio_settings_load(&loaded));
    }
    persisted_size = pending_size = 0;
}

static void assert_default_settings(const folio_settings_t* loaded) {
    folio_settings_t defaults;
    folio_settings_defaults(&defaults);
    assert(memcmp(loaded, &defaults, sizeof(defaults)) == 0);
}

enum { V4_CHECKSUM = 292, V4_SIZE = 296 };
static settings_record_t v4_fixture(uint16_t minutes, uint8_t enabled) {
    // Nondefault values in every preference make accidental resets observable.
    settings_record_t record = {.magic = 0x32534c46u, .version = 4,
        .settings = {.font_size = 42, .margin = 56, .line_gap = 14, .paragraph_gap = 18,
            .refresh_every = 12, .idle_minutes = 30, .timezone_minutes = -300, .justify = 0,
            .auto_resume = 1, .keep_page_on_lock = 10, .library_list = 1, .home_chart = 1,
            .reserved = {0x5b}, .font_path = "/sdcard/fonts/existing-v4.ttf", .footer_hidden = 1,
            .progress_chapter = 1, .underline = 2, .underline_shade = 2,
            .auto_shutdown_enabled = enabled, .auto_shutdown_minutes = minutes}};
    record.checksum = checksum(&record, V4_CHECKSUM);
    return record;
}

static void store_v4_fixture(const settings_record_t* record) {
    memcpy(persisted, record, V4_CHECKSUM);
    memcpy(persisted + V4_CHECKSUM, &record->checksum, sizeof(record->checksum));
    persisted_size = V4_SIZE;
}

static void test_v4_compatibility(void) {
    const struct { uint16_t before, after; } durations[] = {
        {5, 30}, {15, 30}, {30, 30}, {60, 180}, {120, 180}, {180, 180}, {360, 360}
    };
    folio_settings_t loaded;
    for (unsigned i = 0; i < sizeof(durations)/sizeof(durations[0]); ++i) {
        for (uint8_t enabled = 0; enabled <= 1; ++enabled) {
            settings_record_t original = v4_fixture(durations[i].before, enabled);
            store_v4_fixture(&original);
            folio_settings_t expected = original.settings;
            expected.tap_layout = FOLIO_TAP_NEXT_RIGHT;
            expected.auto_shutdown_minutes = durations[i].after;
            assert(folio_settings_load(&loaded));
            // Every other byte/field, including the on/off state, must survive.
            assert(memcmp(&loaded, &expected, sizeof(expected)) == 0);
            assert(persisted_size == V4_SIZE && memcmp(persisted, &original, V4_CHECKSUM) == 0);
            assert(folio_settings_save(&loaded));
            settings_record_t saved;
            memcpy(&saved, persisted, sizeof(saved));
            assert(persisted_size == sizeof(saved) && saved.magic == original.magic && saved.version == 7);
            assert(saved.checksum == checksum(&saved, offsetof(settings_record_t, checksum)));
            assert(folio_settings_load(&loaded) && memcmp(&loaded, &expected, sizeof(expected)) == 0);

            settings_record_t damaged = original;
            damaged.checksum ^= 1u;
            store_v4_fixture(&damaged);
            assert(!folio_settings_load(&loaded));
            assert_default_settings(&loaded);
            assert(memcmp(persisted, &damaged, V4_CHECKSUM) == 0);
            if (durations[i].before != durations[i].after) {
                // This checksum matches only the normalized bytes, never the raw blob.
                // Normalizing before verification must not rescue such corruption.
                damaged = v4_fixture(durations[i].after, enabled);
                damaged.settings.auto_shutdown_minutes = durations[i].before;
                assert(damaged.checksum != checksum(&damaged, V4_CHECKSUM));
                store_v4_fixture(&damaged);
                assert(!folio_settings_load(&loaded));
                assert_default_settings(&loaded);
                assert(memcmp(persisted, &damaged, V4_CHECKSUM) == 0);
            }
        }
    }
    const uint16_t invalid[] = {0, 1, 10, 29, 31, 121, 179, 181, 359, 361, UINT16_MAX};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        for (uint8_t enabled = 0; enabled <= 1; ++enabled) {
            settings_record_t malformed = v4_fixture(invalid[i], enabled);
            store_v4_fixture(&malformed);
            assert(!folio_settings_load(&loaded));
            assert_default_settings(&loaded);
            assert(memcmp(persisted, &malformed, V4_CHECKSUM) == 0);
        }
    }
    // A recognized old duration must not sanitize unrelated invalid fields.
    for (unsigned field = 0; field < 2; ++field) {
        settings_record_t malformed = v4_fixture(5, 1);
        if (field == 0) malformed.settings.font_size = FOLIO_READING_FONT_MAX+1;
        else malformed.settings.auto_shutdown_enabled = 2;
        malformed.checksum = checksum(&malformed, V4_CHECKSUM);
        store_v4_fixture(&malformed);
        assert(!folio_settings_load(&loaded));
        assert_default_settings(&loaded);
    }
    persisted_size = pending_size = 0;
    puts("settings v4: all legacy/new durations, on/off and all other fields preserved; raw checksum first; unknown values rejected");
}

static void test_auto_shutdown(void) {
    const uint16_t durations[] = {30, 180, 360};
    const uint16_t invalid[] = {0, 1, 5, 10, 15, 29, 31, 60, 120, 121, 179, 181, 359, 361, UINT16_MAX};
    folio_settings_t config, loaded;
    assert(folio_settings_load(&config));
    assert(config.auto_shutdown_enabled == 0 && config.auto_shutdown_minutes == 30);
    for (unsigned i = 0; i < sizeof(durations)/sizeof(durations[0]); ++i) {
        config.auto_shutdown_enabled = 1; config.auto_shutdown_minutes = durations[i];
        assert(folio_settings_save(&config) && folio_settings_load(&loaded));
        assert(memcmp(&loaded, &config, sizeof(config)) == 0);
        config.auto_shutdown_enabled = 0;
        assert(folio_settings_save(&config) && folio_settings_load(&loaded));
        assert(memcmp(&loaded, &config, sizeof(config)) == 0);
    }
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        for (uint8_t enabled = 0; enabled <= 1; ++enabled) {
            config.auto_shutdown_minutes = invalid[i];
            config.auto_shutdown_enabled = enabled;
            assert(!folio_settings_save(&config));
            assert(folio_settings_load(&loaded) && loaded.auto_shutdown_minutes == 360 && !loaded.auto_shutdown_enabled);
        }
    }
    config.auto_shutdown_minutes = 30; config.auto_shutdown_enabled = 2;
    assert(!folio_settings_save(&config));
    persisted_size = pending_size = 0;
    puts("settings save: only 30/180/360 accepted, disabled remembers each new duration, default remains off/30");
}

static void test_idle_minutes(void) {
    folio_settings_t loaded;
    for (unsigned version = 2; version <= 4; ++version) {
        for (unsigned before = 0; before <= 60; ++before) {
            settings_record_t record = v4_fixture(180, 1);
            record.version = version;
            record.settings.idle_minutes = (uint16_t)before;
            size_t bytes = version == 2 ? SETTINGS_V2_BYTES : version == 3 ? SETTINGS_V3_BYTES : V4_SIZE;
            size_t end = bytes - sizeof(uint32_t);
            folio_settings_t expected;
            folio_settings_defaults(&expected);
            memcpy(&expected, &record.settings, end - offsetof(settings_record_t, settings));
            if (version == 2) {
                expected.progress_chapter = FOLIO_READER_FOOTER(&expected) == 1;
                if (expected.progress_chapter) expected.reserved[0] &= (uint8_t)~0x60u;
            }
            expected.idle_minutes = before < 5 ? 5 : before > 30 ? 30 : (uint16_t)(((before + 4) / 5) * 5);
            uint32_t sum = checksum(&record, end);
            memcpy((unsigned char*)&record + end, &sum, sizeof(sum));
            memcpy(persisted, &record, bytes); persisted_size = bytes;
            assert(folio_settings_load(&loaded));
            assert(memcmp(&loaded, &expected, sizeof(expected)) == 0);
            assert(!memcmp(persisted, &record, bytes)); // Loading never writes migrated settings.
            assert(folio_settings_save(&loaded));
            assert(folio_settings_load(&loaded) && !memcmp(&loaded, &expected, sizeof(expected)));
        }
    }
    for (unsigned value = 0; value <= 65; ++value) {
        folio_settings_defaults(&loaded); loaded.idle_minutes = (uint16_t)value;
        bool allowed = value >= 5 && value <= 30 && value % 5 == 0;
        assert(folio_settings_save(&loaded) == allowed);
    }
    settings_record_t record = v4_fixture(180, 1);
    record.settings.idle_minutes = 61;
    record.checksum = checksum(&record, V4_CHECKSUM);
    store_v4_fixture(&record);
    assert(!folio_settings_load(&loaded)); assert_default_settings(&loaded);
    record.settings.idle_minutes = 5;
    record.checksum = checksum(&record, V4_CHECKSUM);
    record.settings.idle_minutes = 0; // A checksum of migrated bytes must not validate the original blob.
    store_v4_fixture(&record);
    assert(!folio_settings_load(&loaded)); assert_default_settings(&loaded);
    persisted_size = pending_size = 0;
    puts("idle: v2/v3/v4 recognized 0..60 migrated to 5-minute choices 5..30; all other bytes preserved; invalid saves/raw checksums rejected");
}

static void test_font_preferences(void) {
    const char* paths[] = {"", ":builtin:", ":builtin:hei", ":builtin:kai", ":builtin:yuan",
        ":builtin:future", "/sdcard/fonts/existing.ttf", "/sdcard/fonts/暂未插入的字体.TTF"};
    folio_settings_t loaded;
    assert(folio_settings_load(&loaded));
    for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        settings_record_t record = v4_fixture(180, 1);
        snprintf(record.settings.font_path, sizeof(record.settings.font_path), "%s", paths[i]);
        record.settings.tap_layout = FOLIO_TAP_NEXT_RIGHT;
        assert(folio_settings_save(&record.settings));
        unsigned char before[sizeof(persisted)]; memcpy(before, persisted, sizeof(before));
        assert(folio_settings_load(&loaded));
        assert(!memcmp(&loaded, &record.settings, sizeof(loaded)));
        assert(!memcmp(before, persisted, sizeof(before))); // No resource/card probe or migration write.
        folio_settings_t candidate = loaded;
        snprintf(candidate.font_path, sizeof(candidate.font_path), "%s", ":builtin:failed-choice");
        for (unsigned failure = 0; failure < 3; ++failure) {
            open_failure = failure == 0 ? 2 : 0;
            set_failure = failure == 1 ? 2 : 0;
            commit_failure = failure == 2 ? 2 : 0;
            assert(!folio_settings_save(&candidate));
            open_failure = set_failure = commit_failure = 0;
            assert(folio_settings_load(&loaded));
            assert(!memcmp(&loaded, &record.settings, sizeof(loaded)));
            assert(!memcmp(before, persisted, sizeof(before)));
        }
    }
    persisted_size = pending_size = 0;
    puts("font preferences: stable native/legacy/unknown IDs and external paths roundtrip without resource checks; open/set/commit failures retain bytes");
}

int main(void) {
    test_clock_fit_storage();
    settings_record_t old = v4_fixture(180,1);
    old.version=5;old.settings.weight_step=-2;old.checksum=checksum(&old,V4_CHECKSUM);
    store_v4_fixture(&old);
    folio_settings_t gestures;
    assert(folio_settings_load(&gestures) && gestures.weight_step==-2 && gestures.tap_layout==FOLIO_TAP_NEXT_RIGHT && !gestures.shake_next);
    old.version=6;old.settings.read_orientation=0xff;old.settings.tap_layout=0;old.settings.shake_next=1;
    old.checksum=checksum(&old,offsetof(settings_record_t,checksum));
    memcpy(persisted,&old,sizeof(old));persisted_size=sizeof(old);
    assert(folio_settings_load(&gestures) && gestures.tap_layout==FOLIO_TAP_NEXT_RIGHT && gestures.shake_next && gestures.weight_step==-2);
    assert(!memcmp(persisted,&old,sizeof(old)));
    assert(gestures.read_orientation==FOLIO_READ_UPRIGHT);
    for(unsigned i=0;i<FOLIO_READ_ORIENTATION_COUNT;i++) {
        gestures.read_orientation=i;
        assert(folio_settings_save(&gestures) && folio_settings_load(&gestures) && gestures.read_orientation==i);
    }
    gestures.read_orientation=FOLIO_READ_ORIENTATION_COUNT;
    assert(!folio_settings_save(&gestures));
    gestures.read_orientation=FOLIO_READ_UPRIGHT;
    for(unsigned i=FOLIO_TAP_NEXT_RIGHT;i<=FOLIO_TAP_NEXT_TOP;++i) {
        gestures.tap_layout=i;gestures.shake_next=i%2;
        assert(folio_settings_save(&gestures) && folio_settings_load(&gestures));
        assert(gestures.tap_layout==i && gestures.shake_next==i%2 && gestures.weight_step==-2);
    }
    gestures.tap_layout=5;assert(!folio_settings_save(&gestures));
    gestures.tap_layout=0;assert(!folio_settings_save(&gestures));
    gestures.tap_layout=FOLIO_TAP_NEXT_RIGHT;gestures.shake_next=2;assert(!folio_settings_save(&gestures));
    persisted_size=pending_size=0;
    test_font_preferences();
    test_idle_minutes();
    test_v2_compatibility();
    test_v3_compatibility();
    test_v4_compatibility();
    test_auto_shutdown();
    folio_settings_t config, loaded;
    assert(folio_settings_load(&config));
    assert(config.font_size == 38 && !config.auto_resume && config.home_chart == 0 && config.idle_minutes == 5);
    for(unsigned lock=0;lock<3;++lock)for(unsigned off=0;off<3;++off){
        config.keep_page_on_lock=lock|(off<<2);assert(folio_settings_save(&config));
        assert(folio_settings_load(&loaded)&&FOLIO_LOCK_STYLE(&loaded)==lock&&FOLIO_OFF_STYLE(&loaded)==off);
    }
    config.keep_page_on_lock=3;assert(!folio_settings_save(&config));
    config.keep_page_on_lock=12;assert(!folio_settings_save(&config));config.keep_page_on_lock=0;
    config.font_size=FOLIO_READING_FONT_MAX;
    assert(folio_settings_save(&config) && folio_settings_load(&loaded) && loaded.font_size==FOLIO_READING_FONT_MAX);
    config.font_size = 42;
    for(unsigned i=FOLIO_TURN_NORMAL;i<FOLIO_TURN_COUNT;++i){
        config.page_animation=i;
        assert(folio_settings_save(&config) && folio_settings_load(&loaded) && loaded.page_animation==i);
    }
    config.page_animation=FOLIO_TURN_COUNT;assert(!folio_settings_save(&config));
    config.page_animation=FOLIO_TURN_NORMAL;
    assert(folio_settings_save(&config));
    assert(folio_settings_load(&loaded) && loaded.font_size == 42);
    config.reserved[0]=0x50|9;
    assert(folio_settings_save(&config));
    assert(folio_settings_load(&loaded) && FOLIO_CLOCK_12H(&loaded) && FOLIO_READER_FOOTER(&loaded)==2 && (loaded.reserved[0]&15)==9);
    config.footer_hidden=1;config.progress_chapter=1;config.underline=2;config.underline_shade=2;
    assert(folio_settings_save(&config) && folio_settings_load(&loaded));
    assert(loaded.footer_hidden && loaded.progress_chapter && loaded.underline==2 && loaded.underline_shade==2);
    config.underline=3;assert(!folio_settings_save(&config));config.underline=2;
    config.font_size = FOLIO_READING_FONT_MAX+1;
    assert(!folio_settings_save(&config));
    assert(folio_settings_load(&loaded) && loaded.font_size == 42);
    commit_failure = 2; config.font_size = 50;
    assert(!folio_settings_save(&config));
    assert(folio_settings_load(&loaded) && loaded.font_size == 42);
    commit_failure = 0;
    persisted[20] ^= 0x80;
    assert(!folio_settings_load(&loaded) && loaded.font_size == 38);
    assert(persisted_size != 0); // Bad configuration was not erased.
    init_failure = 3;
    assert(!folio_settings_load(&loaded));
    assert(!folio_settings_save(&loaded));
    assert(persisted_size != 0);

    assert(mkdir(FOLIO_SD_ROOT, 0700) == 0);
    char path[256];
    assert(!folio_session_load(path, sizeof(path)) && path[0] == '\0');
    assert(!folio_session_save("/arbitrary/file.txt"));
    assert(folio_session_save(FOLIO_SD_ROOT "/books/first.txt"));
    assert(folio_session_load(path, sizeof(path)) && strcmp(path, FOLIO_SD_ROOT "/books/first.txt") == 0);
    assert(folio_session_save(FOLIO_SD_ROOT "/books/second.txt"));
    assert(folio_session_load(path, sizeof(path)) && strcmp(path, FOLIO_SD_ROOT "/books/second.txt") == 0);
    FILE* torn = fopen(FOLIO_SD_ROOT "/.folio/session.b", "wb");
    assert(torn != NULL && fwrite("torn", 1, 4, torn) == 4 && fclose(torn) == 0);
    assert(folio_session_load(path, sizeof(path)) && strcmp(path, FOLIO_SD_ROOT "/books/first.txt") == 0);
    assert(folio_session_save(FOLIO_SD_ROOT "/books/third.txt"));
    assert(folio_session_load(path, sizeof(path)) && strcmp(path, FOLIO_SD_ROOT "/books/third.txt") == 0);
    assert(!folio_session_load(path, 2));
    puts("settings: v2/v3/v4 compatibility and 30/180/360 persistence, chart preferences, missing/corrupt NVS, commit failure and torn-session recovery passed");
    return 0;
}
