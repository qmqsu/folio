#include <dirent.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <strings.h>
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#ifdef ESP_PLATFORM
#include "freertos/semphr.h"
#endif
#include "epdiy.h"
#include "folio_activity.h"
#include "folio_catalog.h"
#include "folio_cover.h"
#include "folio_mobi.h"
#include "folio_wallpaper.h"
#include "folio_weread_paths.h"
#include "folio_font.h"
#include "folio_gfx.h"
#include "folio_motion.h"
#include <folio_page_turn.h>
#include "folio_power.h"
#include "folio_reader.h"
#include "folio_settings.h"
#include "folio_clock.h"
#include "folio_storage.h"
#include "book/folio_weread_cache.h"
#include "folio_update.h"
#include "folio_online_update.h"
#include "net/folio_transfer.h"
#include "net/folio_network.h"
#include "net/folio_weread.h"
#include "net/folio_wr_notes.h"
#include "folio_text.h"
#include "read_pico_board.h"
#include "read_pico_init.h"
#include "read_pico_sd.h"
#include "vendor/qrcodegen/qrcodegen.h"

#define EXTERNAL_FONT_LIMIT 31
#define FONT_LIMIT (FOLIO_FONT_BUILTIN_COUNT + EXTERNAL_FONT_LIMIT)
#define KEY_AREA_TOP 1300
#define KEY_AREA_WIDTH 480
#define KEY_PITCH 160

typedef enum {
    VIEW_LIBRARY, VIEW_READING, VIEW_TOOLS, VIEW_TOC, VIEW_BOOKMARKS,
    VIEW_JUMP, VIEW_SETTINGS, VIEW_FONTS, VIEW_SYSTEM, VIEW_ERROR, VIEW_OFF_CONFIRM,
    VIEW_BOOKMARK_DELETE, VIEW_HOME, VIEW_HOME_SETTINGS, VIEW_CATALOG,
    VIEW_DEVICE, VIEW_TRANSFER, VIEW_STORAGE, VIEW_FILES, VIEW_FILE_ACTION,
    VIEW_DELETE_CONFIRM, VIEW_FORMAT_CONFIRM, VIEW_FORMAT_FINAL, VIEW_UPDATE, VIEW_WEREAD, VIEW_WIFI, VIEW_WIFI_EDIT, VIEW_TIME, VIEW_TIME_EDIT, VIEW_LOCK_PREVIEW, VIEW_WALLPAPERS, VIEW_WR_NOTES
} view_t;
static const char* TAG = "folio";
static read_pico_handle_t s_hw;
static folio_font_t* s_font;
static folio_reader_t* s_reader;
static folio_activity_t* s_activity;
static folio_catalog_t* s_catalog;
static size_t *s_shelf_indexes, s_shelf_count, s_library_capacity;
static bool s_library_incomplete;
static char s_search[FOLIO_CATALOG_QUERY_CAP];
static folio_catalog_options_t s_catalog_options;
static bool s_selection_dirty;
static folio_catalog_filter_t s_selected_filter;
static folio_catalog_sort_t s_selected_sort;
static char s_selected_query[FOLIO_CATALOG_QUERY_CAP];
static folio_book_t* s_books;
static folio_settings_t s_settings;
static view_t s_view = VIEW_HOME, s_error_return = VIEW_HOME, s_settings_return = VIEW_SYSTEM;
static view_t s_fonts_return = VIEW_TOOLS, s_power_return = VIEW_SYSTEM;
static char s_error[192], s_active_font[256], s_current_book[256];
/* Inline annotation popup: loaded from the EPUB note sidecar on demand. */
static bool s_note_open;
static char s_note_key[17], s_note_text[2048];
static uint16_t s_note_line_start[512], s_note_line_count, s_note_page, s_note_pages;
static bool note_open(const char* key);
static void marks_open(void);
static void marks_forget(void);
static void marks_draw(void);
static void draw_marks(void);
static bool marks_selecting(void);
static void note_tap(int x, int y);
static char (*s_fonts)[256];
static size_t s_book_count, s_font_count, s_shelf_page, s_list_page, s_pending_bookmark;
static unsigned s_jump_percent, s_settings_tab;
static int64_t s_last_activity;
static bool s_first_present = true, s_card_ready, s_card_probe_pending;
static bool s_card_detaching;
static bool s_activity_save_failed, s_activity_load_failed;
static uint32_t s_home_clock_minute;
static char s_home_battery[16];
static int64_t s_home_status_checked;
static uint32_t s_lock_preview_minute;
static bool s_reader_cover, s_lock_preview_off;
static view_t s_lock_preview_return=VIEW_HOME_SETTINGS;
static size_t s_wallpaper_page,s_wallpaper_count,s_wallpaper_total;
static bool s_overlay_picker;
static char s_wallpaper_path[256];
static const char* s_reader_notice;
static int64_t s_reader_notice_until, s_reader_save_due;
static bool s_reflow_pending;
static folio_transfer_status_t s_transfer_status;
static folio_storage_summary_t s_storage_summary;
static folio_storage_entry_t s_file_entries[7], s_file_selected;
static folio_storage_preview_t s_delete_preview;
static char s_file_directory[FOLIO_STORAGE_PATH_CAP]=FOLIO_SD_ROOT;
static size_t s_file_page, s_file_count, s_file_total;
static bool s_files_show_internal;
static unsigned s_search_keys;
static unsigned s_transfer_tab;
static int64_t s_transfer_exit_retry;
static view_t s_transfer_target;
static bool s_format_armed;
static folio_update_info_t s_update_info;
static bool s_update_ready;
static char s_update_message[192];
// UI owns lifecycle; worker callbacks see only these atomic safety bits.
enum { ONLINE_CARD = 1, ONLINE_POWER = 2, ONLINE_AUTH = 4, ONLINE_CANCEL = 8 };
static atomic_uint s_online_safety;
static bool s_update_local, s_online_confirm, s_online_initialized;
static bool s_online_operation, s_online_install_owned, s_online_network;
static bool s_online_leaving, s_online_card_lost, s_online_wifi_setup;
static bool s_online_stopping;
static view_t s_online_target = VIEW_DEVICE;
static unsigned s_online_wait, s_download_face;
static unsigned s_font_repair_face;
static int64_t s_online_deadline, s_online_draw_at;
static folio_online_snapshot_t s_online_snapshot;
static char s_online_message[192];
static bool online_active(void);
static void online_publish_safety(void);
static void online_cancel(void);
static bool online_leave(view_t target);
static bool online_quiesce(void);
static void refresh_online(void);
static void draw_online_update(void);
static void online_tap(int x, int y);
static bool online_setup_back(void);
static folio_weread_status_t s_wr_status;
static bool s_wr_leaving, s_wr_network_setup, s_wr_open_pending;
static view_t s_wr_target=VIEW_DEVICE;
static char s_wr_open_path[256],s_wr_otp[9],s_wr_reader_path[256];
static uint32_t s_wr_reader_position;
static bool s_wr_reader_cover;
static uint32_t s_wr_open_position;
static size_t s_wr_book_index;
static unsigned s_wr_confirm, s_wr_search_keys;
static bool s_wr_searching;
static char s_wr_query[FOLIO_CATALOG_QUERY_CAP];
static bool s_power_initialized;
static bool s_suspend_pending, s_suspend_power_off;
static void turn_page(bool next);
static void* s_ui_task;
static _Thread_local bool s_file_worker;
static atomic_bool s_file_cancel;
static bool s_ignore_until_release;
static bool s_loading_shelf_cover;
static cst836u_touch_t s_shelf_touch;
// During a synchronous page refresh the sampler owns the touch controller.
// The UI consumes only complete gestures after the sampler has stopped.
typedef struct {
    int16_t sx, sy, x, y;
    bool held;
} turn_gesture_t;
typedef struct {
    turn_gesture_t down, queue[12];
    int64_t started;
    unsigned count;
    bool pressed, cancelled;
} turn_input_t;
static turn_input_t s_turn_input;

static void sample_turn_touch(const cst836u_touch_t* touch, int64_t now) {
    turn_input_t* in = &s_turn_input;
    if (touch->touched) {
        if (!in->pressed) {
            in->started = now;
            in->down.sx = touch->x;
            in->down.sy = touch->y;
            in->pressed = true;
            in->cancelled = false;
        }
        if (touch->count != 1) in->cancelled = true;
        in->down.x = touch->x;
        in->down.y = touch->y;
    } else if (in->pressed) {
        in->pressed = false;
        if (!in->cancelled && now - in->started < 8000000 &&
            in->count < sizeof(in->queue) / sizeof(in->queue[0])) {
            in->down.held = now - in->started >= 600000;
            in->queue[in->count++] = in->down;
        }
    }
}

#ifdef ESP_PLATFORM
static TaskHandle_t s_turn_sampler;
static SemaphoreHandle_t s_turn_stopped;
static atomic_bool s_turn_sampling;

static void turn_sampler(void* unused) {
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (atomic_load(&s_turn_sampling)) {
            cst836u_touch_t touch;
            if (cst836u_read(s_hw.touch, &touch) == ESP_OK)
                sample_turn_touch(&touch, esp_timer_get_time());
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        xSemaphoreGive(s_turn_stopped);
    }
}

static void init_turn_sampler(void) {
    if (!s_hw.touch_ready) return;
    s_turn_stopped = xSemaphoreCreateBinary();
    if (s_turn_stopped && xTaskCreate(turn_sampler, "turn_touch", 3072, NULL, 3, &s_turn_sampler) == pdPASS) return;
    if (s_turn_stopped) vSemaphoreDelete(s_turn_stopped);
    s_turn_sampler = NULL;
    ESP_LOGW(TAG, "Page refresh touch capture unavailable");
}
#endif
static esp_err_t read_ui_touch(cst836u_touch_t* touch) {
    if(!s_shelf_touch.touched)return cst836u_read(s_hw.touch,touch);
    *touch=s_shelf_touch;
    s_shelf_touch=(cst836u_touch_t){0};
    return ESP_OK;
}
static folio_power_event_t s_deferred_power;
bool folio_main_io_cancelled(void) {
    static int64_t next_poll;
    if (s_file_worker) return atomic_load(&s_file_cancel);
    if(xTaskGetCurrentTaskHandle()!=s_ui_task) {
        // Never inherit the previous WeRead worker's stopping flag.
        if(folio_online_update_is_worker())return folio_online_update_cancel_requested();
        return folio_weread_io_cancelled();
    }
    if(s_loading_shelf_cover) {
        static int64_t next_touch;
        if(s_shelf_touch.touched || read_pico_sd_media_lost())return true;
        int64_t now=esp_timer_get_time();
        if(s_hw.touch_ready && now>=next_touch) {
            next_touch=now+15000;
            cst836u_touch_t touch={0};
            if(cst836u_read(s_hw.touch,&touch)==ESP_OK && touch.touched) {
                s_shelf_touch=touch;
                return true;
            }
        }
    }
    if(!s_power_initialized)return false;
    int64_t now=esp_timer_get_time();
    if(now>=next_poll) {
        next_poll=now+250000;
        folio_power_event_t event=folio_power_poll();
        if(event>s_deferred_power)s_deferred_power=event;
        online_publish_safety();
    }
    return folio_power_shutdown_pending();
}
bool folio_storage_cancelled(void) {return read_pico_sd_media_lost() || folio_main_io_cancelled();}
static void show_view(view_t view, bool full);
static void emergency_shutdown(void);
static bool stop_transfer(void) {
    return online_quiesce() && folio_weread_stop() && folio_transfer_stop();
}
// VIEW_TRANSFER means to finish the normal Back action, including a shelf rescan.
static void defer_transfer_exit(view_t target) {
    if (folio_power_shutdown_pending()) return;
    if (s_transfer_exit_retry) {
        if (target == VIEW_OFF_CONFIRM) s_transfer_target = target;
        return;
    }
    s_transfer_target = target;
    s_transfer_exit_retry = esp_timer_get_time() + 500000;
    show_view(VIEW_TRANSFER, false);
}
static void open_book_absolute(size_t index, bool feedback);
static const folio_book_t* resolve_recent(const char* path, folio_book_t* downloaded);
static void enter_update(void);
static void install_update(void);
static void draw_update(void);
static void enter_weread(void);
static void enter_reader_sync(void);
static void open_progress_sync(void);
static void wr_clear_selection(void);
static void draw_weread(void);
static void enter_wifi(void);
static void enter_wifi_from_weread(void);
static void enter_time(void);
static void draw_wifi(void);
static void draw_wifi_edit(void);
static void draw_time(void);
static void draw_time_edit(void);
static bool setup_back(void);
static bool setup_tap(int x,int y);
static void refresh_setup(void);
static void setup_time_received(bool saved);
static bool card_needs_format(void) {
    read_pico_sd_info_t info={0};
    return read_pico_sd_get_info(&info) == ESP_FAIL && info.present && info.needs_format;
}
static const char* card_problem(esp_err_t err, const read_pico_sd_info_t* info) {
    if(err==ESP_ERR_NOT_FINISHED)return "正在识别 TF 卡，请稍候。";
    if(err==ESP_ERR_NOT_FOUND)return "没有检测到 TF 卡，请检查是否插好。";
    if(info->needs_format)return "已检测到 TF 卡，挂载失败。请检查卡上的 FAT32 文件系统。";
    return "TF 卡读取失败，请检查接触后重新扫描。";
}
// Book contents and shelf ordering have separate invalidation rules.
static bool catalog_selection_changed(void) {
    return s_selection_dirty || s_selected_filter != s_catalog_options.filter ||
        s_selected_sort != s_catalog_options.sort || strcmp(s_selected_query, s_search);
}
static void catalog_select(void) {
    s_selected_filter = s_catalog_options.filter;
    s_selected_sort = s_catalog_options.sort;
    snprintf(s_selected_query, sizeof(s_selected_query), "%s", s_search);
    s_selection_dirty = false;
    s_catalog_options.search=s_search;
    if(s_catalog) s_shelf_count=folio_catalog_select(s_catalog,s_books,s_book_count,
        &s_catalog_options,s_shelf_indexes,s_library_capacity);
    else { s_shelf_count=s_book_count; for(size_t i=0;i<s_book_count;++i)s_shelf_indexes[i]=i; }
    /* Card files can be renamed outside the app (WeRead public names, USB
     * transfers). If the catalog no longer recognizes any of them, show the
     * raw scan instead of an empty shelf and let the next sync repair it. */
    if(!s_shelf_count && s_book_count && s_catalog &&
       s_catalog_options.filter==FOLIO_CATALOG_ALL && !s_search[0]) {
        s_shelf_count=s_book_count;
        for(size_t i=0;i<s_book_count;++i)s_shelf_indexes[i]=i;
        (void)folio_catalog_sync(s_catalog,s_books,s_book_count,folio_power_unix_time(),true);
        s_selection_dirty = true;
    }
}
static bool catalog_save(void) {
    return !s_catalog || !s_card_ready || !folio_catalog_dirty(s_catalog) ||
        (!read_pico_sd_media_lost() && folio_catalog_save(s_catalog));
}
static void catalog_close(void) { folio_catalog_free(s_catalog); s_catalog=NULL; }
static void activity_track(bool reading, bool interaction) {
    uint64_t before=folio_activity_total_seconds(s_activity);
    folio_activity_update(s_activity, esp_timer_get_time(), folio_power_unix_time(),
        s_settings.timezone_minutes, reading && s_reader != NULL && s_card_ready, interaction);
    uint64_t after=folio_activity_total_seconds(s_activity);
    if(s_reader && s_current_book[0] && after>before) {
        (void)folio_catalog_add_reading(s_catalog,s_current_book,after-before);
        folio_weread_record_time(s_current_book,after-before);
    }
}
static void activity_record_book(void) {
    if (s_reader && s_current_book[0]) {
        (void)folio_activity_touch_book(s_activity, s_current_book, folio_reader_title(s_reader),
            folio_reader_percent(s_reader), folio_reader_page_number(s_reader), folio_reader_position(s_reader));
        folio_weread_record(s_current_book,folio_reader_anchor(s_reader),folio_reader_percent(s_reader));
    }
}
static bool activity_flush(void) {
    if (!s_activity) return true;
    s_activity_save_failed = !folio_activity_save(s_activity);
    if(!folio_weread_flush())ESP_LOGW(TAG,"WeRead local synchronization record was not saved");
    if (s_activity_save_failed) ESP_LOGW(TAG, "activity save: %s", folio_activity_error(s_activity));
    return !s_activity_save_failed;
}
static void activity_close(void) {
    // All callers settle and attempt saving in close_reader first. A failed
    // emergency write must not be retried repeatedly before the PMU reply.
    folio_activity_free(s_activity); s_activity = NULL;
}
static bool s_page_turn_pending, s_page_turn_next;
#include "folio_ui.inc"

static void scan_fonts(void) {
    s_font_count = 0;
    if (s_fonts == NULL) s_fonts = calloc(FONT_LIMIT, sizeof(*s_fonts));
    if (s_fonts == NULL) return;
    for (unsigned i = 0; i < FOLIO_FONT_BUILTIN_COUNT; ++i)
        snprintf(s_fonts[s_font_count++], sizeof(*s_fonts), "%s", folio_font_builtin_path(i));
    if (!s_card_ready) return;
    DIR* dir = opendir(FOLIO_SD_ROOT "/fonts");
    if (dir == NULL) return;
    struct dirent* entry;
    while (s_font_count < FONT_LIMIT && (entry = readdir(dir)) != NULL) {
        const char* ext = strrchr(entry->d_name, '.');
        if (ext == NULL || strcasecmp(ext, ".ttf") != 0) continue;
        int n = snprintf(s_fonts[s_font_count], sizeof(*s_fonts), FOLIO_SD_ROOT "/fonts/%s", entry->d_name);
        if (n > 0 && (size_t)n < sizeof(*s_fonts)) ++s_font_count;
    }
    closedir(dir);
}

enum {
    SHAKE_QUIET_US = 300000,
    SHAKE_SAMPLE_US = 80000,
    SHAKE_IO_RETRY_US = 1000000,
    SHAKE_CONFIG_CHECK_US = 2000000,
    SHAKE_PROBE_RETRY_US = 5000000,
};

static int64_t s_next_shake_poll, s_next_shake_check;
static bool s_shake_configured;
static folio_motion_detector_t s_shake_detector;

static void refresh_shake(bool touching, int64_t now) {
    if(!s_settings.shake_next || !s_reader || s_view!=VIEW_READING || s_suspend_pending || marks_selecting()) {
        if(sc7a20h_powered(s_hw.sensor) && (s_shake_configured || now>=s_next_shake_poll)) {
            if(sc7a20h_power_down(s_hw.sensor)!=ESP_OK)s_next_shake_poll=now+SHAKE_IO_RETRY_US;
        }
        s_shake_configured=false;
        folio_motion_reset(&s_shake_detector);
        return;
    }
    if(touching) {
        folio_motion_start(&s_shake_detector,now/1000);
        s_next_shake_poll=now+SHAKE_QUIET_US;
        return;
    }
    if(now<s_next_shake_poll)return;
    if(!s_hw.sensor_ready && read_pico_probe_sensor(&s_hw)!=ESP_OK) {
        s_next_shake_poll=now+SHAKE_PROBE_RETRY_US;
        return;
    }
    if(s_shake_configured && now>=s_next_shake_check) {
        s_shake_configured=sc7a20h_check_sampling(s_hw.sensor)==ESP_OK;
        s_next_shake_check=now+SHAKE_CONFIG_CHECK_US;
    }
    if(!s_shake_configured || !sc7a20h_powered(s_hw.sensor)) {
        sc7a20h_sensor_config_t config=SC7A20H_CONFIG_IDLE;
        s_shake_configured=sc7a20h_apply_config(s_hw.sensor,&config)==ESP_OK;
        folio_motion_start(&s_shake_detector,now/1000);
        s_next_shake_check=now+SHAKE_CONFIG_CHECK_US;
        s_next_shake_poll=now+(s_shake_configured?SHAKE_QUIET_US:SHAKE_IO_RETRY_US);
        return;
    }
    s_next_shake_poll=now+SHAKE_SAMPLE_US;
    sc7a20h_sample_t sample;
    esp_err_t read_error=sc7a20h_read_xyz(s_hw.sensor,&sample);
    if(read_error!=ESP_OK) {
        folio_motion_drop_sample(&s_shake_detector);
        if(read_error!=ESP_ERR_NOT_FOUND)s_shake_configured=false;
        s_next_shake_poll=now+(read_error==ESP_ERR_NOT_FOUND?SHAKE_SAMPLE_US:SHAKE_IO_RETRY_US);
        return;
    }
    int horizontal=sample.x_mg;
    switch(s_settings.read_orientation) {
        case FOLIO_READ_INVERTED: horizontal=-sample.x_mg; break;
        case FOLIO_READ_LEFT: horizontal=sample.y_mg; break;
        case FOLIO_READ_RIGHT: horizontal=-sample.y_mg; break;
        default: break;
    }
    folio_motion_event_t event=folio_motion_update(&s_shake_detector,
        horizontal,sample.y_mg,sample.z_mg,now/1000);
    if(event!=FOLIO_MOTION_NONE) {
        s_last_activity=now;
        activity_track(true,true);
        turn_page(event==FOLIO_MOTION_NEXT);
    }
}

static bool save_reader(void) {
    activity_track(false, false);
    if (s_reader == NULL || folio_reader_save(s_reader)) return true;
    show_error(folio_reader_error(s_reader), s_view);
    return false;
}
static void close_reader(void) {
    marks_forget();
    s_turn_input = (turn_input_t){0};
    folio_page_turn_release();
    if (s_card_detaching || read_pico_sd_media_lost()) {
        folio_reader_discard(s_reader); s_reader=NULL;
        return;
    }
    activity_track(false, false); activity_record_book(); activity_flush();
    if (s_reader != NULL) folio_reader_close(s_reader);
    s_reader = NULL;
}
static void show_root(view_t view) {
    if(online_active() && !online_leave(view))return;
    s_online_wifi_setup=false;
    if (!save_reader()) return;
    if(view==VIEW_HOME || view==VIEW_LIBRARY) {
        folio_network_status_t network;folio_network_get_status(&network);
        if(network.running && !stop_transfer())return;
    }
    int64_t t0 = esp_timer_get_time();
    close_reader();
    int64_t t1 = esp_timer_get_time();
    if (view == VIEW_LIBRARY || view == VIEW_HOME) refresh_library_if_stale(view);
    int64_t t2 = esp_timer_get_time();
    show_view(view, true);
    ESP_LOGD(TAG, "root close=%lld refresh=%lld draw=%lld ms", (long long)(t1 - t0) / 1000,
             (long long)(t2 - t1) / 1000, (long long)(esp_timer_get_time() - t2) / 1000);
}
static void show_library(void) { show_root(VIEW_LIBRARY); }
// A cloud download can be present on a full card shelf without appearing in
// the bounded local list. Reopen only the validated WeRead file in books/.
static const folio_book_t* resolve_book(const char* path, folio_book_t* downloaded) {
    for (size_t i = 0; i < s_book_count; ++i)
        if (!strcmp(path, s_books[i].path)) return &s_books[i];
    char id[64];
    struct stat info;
    if (!folio_wr_path_id(path, id, sizeof(id)) || strlen(path) >= sizeof(downloaded->path) ||
        stat(path, &info) || !S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > INT32_MAX) return NULL;
    snprintf(downloaded->path, sizeof(downloaded->path), "%s", path);
    snprintf(downloaded->title, sizeof(downloaded->title), "%s", id);
    downloaded->size = (uint32_t)info.st_size;
    return downloaded;
}
// Use the same check for the Home status and for reopening the book.
static const folio_book_t* resolve_recent(const char* path, folio_book_t* downloaded) {
    if (!s_card_ready) return NULL;
    const folio_book_t* book = resolve_book(path, downloaded);
    if (!book || book == downloaded) return book;
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode) ? book : NULL;
}
static void open_book(const folio_book_t* book, bool feedback);
static const folio_book_t* find_recent_book(const folio_recent_book_t* recent) {
    if (!recent || !recent->title[0]) return NULL;
    for (size_t i = 0; i < s_book_count; ++i)
        if (!strcmp(s_books[i].title, recent->title)) return &s_books[i];
    /* Public WeRead EPUBs append （author）; a renamed file still matches by
     * the title prefix, so the reading history survives the rename. */
    size_t n = strlen(recent->title);
    for (size_t i = 0; i < s_book_count; ++i) {
        const char* name = strrchr(s_books[i].path, '/');
        name = name ? name + 1 : s_books[i].path;
        if (strncmp(name, recent->title, n)) continue;
        char next = name[n];
        if (!next || next == '(' || next == '\xef' || next == ' ' || next == '.') return &s_books[i];
    }
    return NULL;
}
static void open_recent(size_t index) {
    const folio_recent_book_t* recent = folio_activity_recent(s_activity, index);
    if (!recent) { show_library(); return; }
    // The cached shelf may predate a card change made outside this device.
    folio_book_t downloaded;
    if (s_library_fresh) {
        const folio_book_t* cached = resolve_recent(recent->path, &downloaded);
        if (cached) { open_book(cached, true); return; }
    }
    // One rescan also handles path migrations. Re-fetch history after relocation.
    if (s_card_ready) {
        refresh_library();
        recent = folio_activity_recent(s_activity, index);
        if (!recent) { show_library(); return; }
        const folio_book_t* book = resolve_book(recent->path, &downloaded);
        if (book) { open_book(book, true); return; }
    }
    const folio_book_t* renamed = find_recent_book(recent);
    if (renamed) { open_book(renamed, true); return; }
    show_error("书架中没有找到这本书。请将原文件放回 books 目录，阅读记录会保留。", VIEW_HOME);
}
static void open_book_absolute(size_t index, bool feedback) {
    if (index < s_book_count) open_book(&s_books[index], feedback);
}
static void open_book(const folio_book_t* book, bool feedback) {
    if (!book || !s_font || !save_reader()) return;
    close_reader();
    int64_t open_t0 = esp_timer_get_time();
    // Large books are read in full to build caches on their first open.
    if (feedback) show_busy_hint("正在打开书籍", book->size >= 2u * 1024 * 1024 ?
                                 "大书首次打开较慢，之后会快很多" : NULL);
    ESP_LOGD(TAG, "open busy screen %lld ms", (long long)((esp_timer_get_time() - open_t0) / 1000));
    (void)folio_font_set_size(s_font, s_settings.font_size);
    folio_reader_options_t options = reader_options();
    s_reader = folio_reader_open_with_options(book, s_font, &options);
    if (s_reader == NULL) { show_error(folio_reader_last_error(), VIEW_LIBRARY); return; }
    uint32_t restored_position=0;
    bool restored=folio_weread_local_position(book->path,&restored_position) &&
                  folio_reader_seek_anchor(s_reader,restored_position);
    if (s_catalog && folio_catalog_touch(s_catalog, book->path, folio_power_unix_time()) &&
        (s_catalog_options.filter != FOLIO_CATALOG_ALL || s_catalog_options.sort == FOLIO_CATALOG_SORT_RECENT))
        s_selection_dirty = true;
    snprintf(s_current_book, sizeof(s_current_book), "%s", book->path);
    s_reader_cover=folio_reader_page_number(s_reader)==1 && !(restored && restored_position);s_reader_notice=NULL;
    s_note_open=false;
    marks_open();
    activity_record_book(); activity_flush();
    if (!folio_session_save(s_current_book)) {
        show_error("上次阅读的书籍未能保存，当前仍可阅读。请检查 TF 卡空间。", VIEW_READING); return;
    }
    const char* save_error = folio_reader_error(s_reader);
    if (save_error != NULL && *save_error) { show_error(save_error, VIEW_READING); return; }
    ESP_LOGD(TAG, "open before draw %lld ms", (long long)((esp_timer_get_time() - open_t0) / 1000));
    show_view(VIEW_READING, true);
    ESP_LOGD(TAG, "open shown %lld ms", (long long)((esp_timer_get_time() - open_t0) / 1000));
    if(!catalog_save())show_error("这次阅读的书架记录尚未保存，请检查 TF 卡空间。",VIEW_READING);
}
// Call only after releasing the previous font. Preference and active identity
// differ while a missing card/resource is temporarily using a recovery font.
static bool open_active_font(const char* path) {
    s_active_font[0] = '\0';
    if (!path || !*path || (!folio_font_is_builtin_path(path) && !s_card_ready)) return false;
    s_font = folio_font_open(path, s_settings.font_size);
    if (s_card_ready && s_font) folio_font_enable_fallback(s_font, path);
    folio_font_set_weight(s_font,s_settings.weight_step);
    if (s_font) snprintf(s_active_font, sizeof(s_active_font), "%s", path);
    return s_font != NULL;
}
static void load_system_font(void) {
    const char* desired = s_settings.font_path[0] ? s_settings.font_path : FOLIO_FONT_BUILTIN_PATH;
    if (!open_active_font(desired) && strcmp(desired, FOLIO_FONT_BUILTIN_PATH))
        (void)open_active_font(FOLIO_FONT_BUILTIN_PATH);
    // A missing/corrupt primary resource must not hide the other verified
    // built-in faces, including the TF-card fallback in /folio-fonts.
    if (!s_font) {
        for (unsigned i = 1; i < FOLIO_FONT_BUILTIN_COUNT; ++i)
            if (open_active_font(folio_font_builtin_path(i))) break;
    }
    if (!s_font && s_card_ready)
        s_font = folio_font_open_first_on_card(s_settings.font_size, s_active_font, sizeof(s_active_font));
    ESP_LOGI(TAG, "System font: %s", !s_font ? "unavailable" :
        folio_font_is_builtin_path(s_active_font) ? "built-in" : "TF card");
}
static bool wait_card_ready(read_pico_sd_info_t* info) {
    int64_t started=esp_timer_get_time();
    for(;;) {
        folio_power_event_t event=folio_power_poll();
        if(event>s_deferred_power)s_deferred_power=event;
        if(event==FOLIO_POWER_SHUTDOWN_NOW || folio_power_shutdown_pending())return false;
        esp_err_t error=read_pico_sd_get_info(info);
        s_card_probe_pending=error==ESP_ERR_NOT_FINISHED || info->error==ESP_ERR_NOT_FINISHED;
        if(!s_card_probe_pending)return error==ESP_OK && info->mounted;
        if(esp_timer_get_time()-started>=15000000)return false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
static void migrate_wallpaper_size(void) {
    if (FOLIO_OFF_STYLE(&s_settings) != 2 || !folio_storage_lock(500)) return;
    uint8_t *cached = NULL;
    unsigned w = 0, h = 0;
    bool old_size = folio_storage_wallpaper_cache_load(&cached, &w, &h) &&
                    (w != 684 || h != 1216);
    free(cached);
    char path[256], error[128];
    folio_wallpaper_image_t image = {0};
    if (old_size && folio_storage_wallpaper_load(path, sizeof(path)) &&
        folio_storage_validate_parent(path, error, sizeof(error)) &&
        folio_wallpaper_decode_cropped(path, 684, 1216, &image, error, sizeof(error))) {
        (void)folio_storage_wallpaper_save_prepared(path, image.pixels, image.width, image.height,
                                                    error, sizeof(error));
    }
    folio_wallpaper_image_free(&image);
    folio_storage_unlock();
}
static void load_card_to_view(bool remount, bool resume, view_t target, bool hotplug) {
    if(s_card_detaching)return;
    if(!stop_transfer())return;
    if(folio_power_shutdown_pending()){emergency_shutdown();return;}
    folio_storage_cancel_delete();s_format_armed=false;s_update_ready=false;
    activity_track(false, false); activity_record_book();
    if (s_card_ready && !activity_flush()) {
        show_error("阅读统计尚未保存，请检查 TF 卡后重试。当前记录仍保留在内存中。", s_view); return;
    }
    if(!catalog_save()) {show_error("书架记录尚未保存，请检查 TF 卡后重试。",s_view);return;}
    close_reader(); catalog_close(); folio_font_close(s_font); s_font = NULL; s_active_font[0] = '\0';
    activity_close(); folio_cover_clear_cache();
    if (remount) (void)read_pico_sd_remount();
    read_pico_sd_info_t info = {0};
    s_card_ready=wait_card_ready(&info);
    if(folio_power_shutdown_pending()){emergency_shutdown();return;}
    s_book_count=s_shelf_count=0;
    s_activity_save_failed = s_activity_load_failed = false;
    if (s_card_ready) {
        migrate_wallpaper_size();
        char wallpaper_error[128];
        if(!folio_storage_prepare_wallpapers(wallpaper_error,sizeof(wallpaper_error)))
            ESP_LOGW(TAG,"picture directory preparation: %s",wallpaper_error);
        s_catalog=folio_catalog_open();
        s_activity = folio_activity_open();
        s_activity_load_failed = !s_activity || folio_activity_error(s_activity)[0] != '\0';
    }
    // Internal resources and NVS preferences do not depend on a mounted TF card.
    // Recovery must never rewrite a remembered choice merely because loading fails.
    load_system_font();

    s_view = VIEW_HOME;
    if (s_font != NULL && s_card_ready) {
        // An automatic insertion must not synchronously re-export legacy EPUBs.
        // Ordinary shelf navigation performs any deferred migration.
        scan_library(!hotplug);
        ESP_LOGI(TAG,"Card state: mounted=%u books=%u reading_seconds=%llu",s_card_ready,(unsigned)s_book_count,
            (unsigned long long)folio_activity_total_seconds(s_activity));
        char last_book[256] = {0};
        bool has_last = folio_session_load(last_book, sizeof(last_book));
        char migrated[256];if(has_last&&folio_weread_cache_public_path(last_book,migrated,sizeof(migrated))){
            snprintf(last_book,sizeof(last_book),"%s",migrated);(void)folio_session_save(last_book);}

        if (has_last && !s_activity_load_failed && !folio_activity_recent_count(s_activity)) {
            for (size_t i = 0; i < s_book_count; ++i) if (strcmp(last_book, s_books[i].path) == 0) {
                (void)folio_activity_touch_book(s_activity, last_book, s_books[i].title, 0, 0, 0);
                activity_flush(); break;
            }
        }
        const folio_recent_book_t* recent = folio_activity_recent(s_activity, 0);
        for(size_t i=folio_activity_recent_count(s_activity);i>0;--i) {
            const folio_recent_book_t* item=folio_activity_recent(s_activity,i-1);
            const folio_catalog_metadata_t* meta=folio_catalog_metadata(s_catalog,item->path);
            if (meta && !meta->read && folio_catalog_touch(s_catalog, item->path, 0))
                s_selection_dirty = true;
        }
        (void)catalog_save();
        if (catalog_selection_changed()) catalog_select();
        snprintf(s_current_book, sizeof(s_current_book), "%s", recent ? recent->path : "");
        if (resume && s_settings.auto_resume && has_last) {
            folio_book_t downloaded;
            const folio_book_t* book = resolve_book(last_book, &downloaded);
            if (book) {
                if(book!=&downloaded){
                    size_t slot=(size_t)(book-s_books);
                    for(size_t i=0;i<s_shelf_count;++i)if(s_shelf_indexes[i]==slot){
                        s_shelf_page=i/library_page_size();break;
                    }
                }
                open_book(book, true); return;
            }
        }
    }
    show_view(target, true);
}
static void load_card(bool remount, bool resume) {
    load_card_to_view(remount, resume, VIEW_HOME, false);
}
static void refresh_card_probe(void) {
    static int64_t next_attempt;
    if (s_card_detaching || s_card_ready || online_active() || s_suspend_pending) return;
    // Rebuild card users only on idle navigation pages and preserve the current page.
    if (s_view != VIEW_HOME && s_view != VIEW_LIBRARY && s_view != VIEW_DEVICE &&
        s_view != VIEW_SYSTEM && s_view != VIEW_SETTINGS) return;
    folio_network_status_t network;
    folio_network_get_status(&network);
    if (network.running || folio_weread_busy()) return;
    read_pico_sd_info_t info = {0};
    esp_err_t err = read_pico_sd_get_info(&info);
    if (err == ESP_ERR_NOT_FINISHED || info.error == ESP_ERR_NOT_FINISHED) {
        s_card_probe_pending = true;
        return;
    }
    s_card_probe_pending = false;
    if (!info.present) { next_attempt = 0; return; }
    if (err == ESP_OK && info.mounted) {
        if(s_font)show_busy_hint("已识别 TF 卡","正在读取书架和阅读记录");
        load_card_to_view(false, false, s_view, true);
        return;
    }
    int64_t now = esp_timer_get_time();
    if (info.needs_format || now < next_attempt) return;
    next_attempt = now + 10000000;
    s_card_probe_pending = read_pico_sd_remount() == ESP_ERR_NOT_FINISHED;
}
static bool handle_card_lost(void) {
    s_card_detaching=true;
    s_card_ready=false;
    marks_forget();wr_clear_selection();
    if(online_active()) {
        s_online_card_lost=true;
        atomic_fetch_and(&s_online_safety,~(unsigned)ONLINE_CARD);
        online_cancel();
        return false;
    }
    s_online_card_lost=false;s_online_wifi_setup=false;
    if (!folio_weread_stop() || !folio_transfer_stop()) return false;
    ESP_LOGW(TAG, "Card lost: closing reader and returning to HOME");
    folio_storage_cancel_delete(); s_format_armed = false; s_update_ready = false;
    folio_reader_discard(s_reader); s_reader=NULL;
    folio_weread_forget_card();
    s_wr_leaving=s_wr_open_pending=s_wr_network_setup=false;
    s_wr_reader_path[0]=s_wr_open_path[0]=s_current_book[0]=0;
    s_reader_save_due=0; s_reflow_pending=false;
    catalog_close(); activity_close(); folio_cover_clear_cache();
    folio_font_disable_fallback(s_font);
    // A resident native font remains usable even when its resource later becomes
    // unavailable. Do not replace it with Songti merely because the card vanished.
    if (!s_font || folio_font_paged_asset(s_font) || !folio_font_is_builtin_path(s_active_font) || !folio_font_builtin_label(s_active_font)) {
        folio_font_close(s_font); s_font=NULL; s_active_font[0]=0;
    }
    if (read_pico_sd_sync()!=ESP_OK) return false;
    if (!s_font) {
        s_font=folio_font_open_builtin(s_settings.font_size);
        if (s_font) {
            folio_font_set_weight(s_font,s_settings.weight_step);
            snprintf(s_active_font,sizeof(s_active_font),"%s",FOLIO_FONT_BUILTIN_PATH);
        }
    }
    s_book_count=s_shelf_count=s_shelf_page=0; s_library_fresh=false;
    s_card_detaching=false; s_ignore_until_release=true;
    show_view(VIEW_HOME, true);
    return true;
}
static bool rescan_library(void) {
    view_t origin=s_view;
    if(!s_card_ready)load_card(true,false);
    else {folio_cover_clear_cache();refresh_library();}
    if(!s_card_ready && s_view!=VIEW_ERROR && !folio_power_shutdown_pending()){
        read_pico_sd_info_t info={0};
        esp_err_t err=read_pico_sd_get_info(&info);
        show_error(card_problem(err,&info),origin);
    }
    return s_card_ready && !folio_power_shutdown_pending();
}
static void advance_pages(bool next, unsigned count) {
    if (s_note_open) {
        note_tap(next ? width() * 3 / 4 : width() / 4, height() / 2);
        return;
    }
    activity_track(false, false);
    (void)folio_font_set_size(s_font, s_settings.font_size);
    s_reader_notice=NULL;
    if(s_reader_cover && next){s_reader_cover=false;show_view(VIEW_READING,true);return;}
    if(!s_reader_cover && !next && folio_reader_page_number(s_reader)==1 &&
        folio_cover_draw(s_current_book,fb(),(EpdRect){48,48,588,1120})){
        s_reader_cover=true;show_view(VIEW_READING,true);return;
    }
    bool changed = !s_reader_cover && folio_reader_turn(s_reader, next);
    if (!changed) {
        const char* error = folio_reader_error(s_reader);
        if (error != NULL && *error) show_error(error, VIEW_READING);
        else {s_reader_notice=next?"已经是最后一页":"已经是第一页";s_reader_notice_until=esp_timer_get_time()+2000000;
            show_view(VIEW_READING,false);activity_track(true,false);}
        return;
    }
    // Keep every layout step and render just the final page of a burst.
    for (unsigned i = 1; i < count && !folio_power_shutdown_pending() && !read_pico_sd_media_lost(); ++i) {
        if (!folio_reader_turn(s_reader, next)) {
            const char* error = folio_reader_error(s_reader);
            if (error && *error) {
                s_reader_save_due = esp_timer_get_time() + 3000000;
                show_error(error, VIEW_READING);
                return;
            }
            break;
        }
    }
    s_page_turn_pending = true;
    s_page_turn_next = next;
    show_view(VIEW_READING, false);
    s_page_turn_pending = false;
    // Progress is persisted after the reader pauses; every exit path saves too.
    s_reader_save_due = esp_timer_get_time() + 3000000;
}

static void turn_pages(bool next, unsigned count) {
#ifdef ESP_PLATFORM
    bool capture = s_turn_sampler && s_hw.touch_ready && !s_note_open && !s_ignore_until_release && !marks_selecting();
    if (capture) {
        atomic_store(&s_turn_sampling, true);
        xTaskNotifyGive(s_turn_sampler);
    }
#endif
    advance_pages(next, count);
#ifdef ESP_PLATFORM
    if (capture) {
        atomic_store(&s_turn_sampling, false);
        xSemaphoreTake(s_turn_stopped, portMAX_DELAY);
    }
#endif
    if (s_view != VIEW_READING || s_note_open || marks_selecting()) s_turn_input = (turn_input_t){0};
}

static void turn_page(bool next) { turn_pages(next, 1); }
static void refresh_reader_save(void) {
    if (!s_reader_save_due || esp_timer_get_time() < s_reader_save_due) return;
    s_reader_save_due = 0;
    if (s_reader != NULL && !folio_reader_save(s_reader) && s_view == VIEW_READING)
        show_error(folio_reader_error(s_reader), VIEW_READING);
}
static void move_list(int direction) {
    size_t* page = s_view == VIEW_LIBRARY ? &s_shelf_page : &s_list_page;
    size_t count = s_view == VIEW_LIBRARY ? s_shelf_count : s_view == VIEW_TOC ? folio_reader_chapter_count(s_reader) :
        s_view == VIEW_BOOKMARKS ? folio_reader_bookmark_count(s_reader) : s_font_count;
    if (direction < 0 && *page > 0) --*page;
    else if (direction > 0 && (*page + 1) * (s_view == VIEW_LIBRARY ? library_page_size() : list_rows()) < count) ++*page;
    else return;
    show_view(s_view, false);
}
static void change_setting(int row, int direction) {
    folio_settings_t previous = s_settings;
    int value;
    switch (row) {
        case 0: value = s_settings.font_size + direction * 2; if (value >= 24 && value <= FOLIO_READING_FONT_MAX) s_settings.font_size = value; break;
        case 1: value = s_settings.line_gap + direction * 2; if (value >= 0 && value <= 24) s_settings.line_gap = value; break;
        case 2: value = s_settings.paragraph_gap + direction * 4; if (value >= 0 && value <= 32) s_settings.paragraph_gap = value; break;
        case 3: value = s_settings.margin + direction * 8; if (value >= 24 && value <= 80) s_settings.margin = value; break;
        case 4: s_settings.reserved[0] ^= 0x80u; break;
        case 5: value = s_settings.refresh_every + direction; if (value >= 1 && value <= 32) s_settings.refresh_every = value; break;
        case 6:
            value = s_settings.idle_minutes + direction * FOLIO_IDLE_MINUTES_STEP;
            if (value >= FOLIO_IDLE_MINUTES_MIN && value <= FOLIO_IDLE_MINUTES_MAX) s_settings.idle_minutes = value;
            break;
        case 7: s_settings.auto_resume = !s_settings.auto_resume; break;
        case 8: break; /* Lock appearance lives in personalization. */
        case 9: s_settings.footer_hidden = !s_settings.footer_hidden; break;
        case 10: s_settings.reserved[0]=(uint8_t)((s_settings.reserved[0]&~0x60u)|(direction?0x40u:0)); break;
        case 11: s_settings.progress_chapter=direction!=0; break;
        case 12: if(direction>=0 && direction<=2)s_settings.underline=(uint8_t)direction; break;
        case 13: if(direction>=0 && direction<=2)s_settings.underline_shade=(uint8_t)direction; break;
        case 14: s_settings.auto_shutdown_enabled=!s_settings.auto_shutdown_enabled; break;
        case 15:
            if(!s_settings.auto_shutdown_enabled || direction<0 || (unsigned)direction>=AUTO_SHUTDOWN_CHOICES)return;
            s_settings.auto_shutdown_minutes=auto_shutdown_minutes[direction];break;
        case 16:
            value = s_settings.weight_step + direction;
            if (!folio_font_has_weight(s_font) || value < -2 || value > 2) return;
            s_settings.weight_step = (int8_t)value;
            folio_font_set_weight(s_font,value);
            break;
        default: return;
    }
    if (memcmp(&previous, &s_settings, sizeof(previous)) == 0) return;
    if(row==6 || row==14 || row==15) {
        if(!folio_settings_save(&s_settings)) {
            s_settings=previous;
            show_error(row==6?"空闲锁屏设置未能保存，已恢复之前的选择。":"自动关机设置未能保存，已恢复之前的选择。",VIEW_SETTINGS);
        } else show_view(VIEW_SETTINGS,false);
        return;
    }
    bool okay = folio_font_set_size(s_font, s_settings.font_size);
    // Reflowing a deep page re-lays the book from its start; do it once when the
    // reader is shown again instead of on every settings tap.
    if (okay && s_reader != NULL && (row <= 4 || row == 9 || row == 12 || row == 13)) s_reflow_pending = true;
    if (!okay) {
        s_settings = previous; (void)folio_font_set_size(s_font, previous.font_size);
        if (s_reader != NULL) { folio_reader_options_t options = reader_options(); (void)folio_reader_set_options(s_reader, &options); }
        show_error("这次排版调整未能完成，已恢复之前的设置。", VIEW_SETTINGS); return;
    }
    if (!folio_settings_save(&s_settings)) {
        show_error("设置已应用，但未能保存到设备。重新启动后可能恢复之前的设置。", VIEW_SETTINGS); return;
    }
    show_view(VIEW_SETTINGS, false);
}
// Reopen instead of swapping the reader's font pointer: same-size faces have
// different metrics, and all pagination/checkpoint caches must be rebuilt.
static bool reopen_font_reader(const folio_book_t* book, uint32_t anchor, bool cover) {
    if (!s_font || !book || !s_card_ready) return false;
    (void)folio_font_set_size(s_font, s_settings.font_size);
    folio_reader_options_t options = reader_options();
    s_reader = folio_reader_open_with_options(book, s_font, &options);
    if (!s_reader) return false;
    // Opening itself may save a reflowed page start. Seek the captured byte
    // anchor explicitly, including on rollback, rather than trusting that save.
    char book_id[FOLIO_WEREAD_ID_CAP];
    bool (*seek)(folio_reader_t*,uint32_t) = folio_wr_path_id(book->path,book_id,sizeof(book_id)) ?
        folio_reader_seek_anchor : folio_reader_seek;
    if (*folio_reader_error(s_reader) || !seek(s_reader, anchor) || *folio_reader_error(s_reader)) {
        folio_reader_close(s_reader); s_reader = NULL;
        return false;
    }
    s_reader_cover = cover; s_reader_notice = NULL;
    return true;
}
static void select_font(size_t index) {
    if (index >= s_font_count || !save_reader()) return;
    folio_settings_t candidate = s_settings;
    snprintf(candidate.font_path, sizeof(candidate.font_path), "%s", s_fonts[index]);
    const char* desired = s_settings.font_path[0] ? s_settings.font_path : FOLIO_FONT_BUILTIN_PATH;
    if (s_font && !strcmp(s_active_font, s_fonts[index])) {
        // Explicitly choosing the temporary fallback replaces a remembered,
        // unavailable choice even though no font object needs to be reloaded.
        if (strcmp(desired, candidate.font_path)) {
            if (!folio_settings_save(&candidate)) {
                show_error("字体选择未能保存，已保留之前的选择。", s_fonts_return); return;
            }
            s_settings = candidate;
        }
        show_view(s_fonts_return, true); return;
    }
    bool had_reader = s_reader != NULL, previous_cover = s_reader_cover;
    uint32_t anchor = had_reader ? folio_reader_anchor(s_reader) : 0;
    folio_book_t downloaded;
    const folio_book_t* book = had_reader ? resolve_book(s_current_book, &downloaded) : NULL;
    if (had_reader && !book) {
        show_error("当前书籍无法读取，请检查 TF 卡。", s_fonts_return); return;
    }
    char previous_font[256];
    snprintf(previous_font, sizeof(previous_font), "%s", s_active_font);
    show_busy("正在加载字体");
    close_reader(); folio_cover_clear_cache();
    // Two full TTFs may exceed PSRAM. Release first, then perform an explicit,
    // fallible rollback; never publish a candidate preference before it works.
    folio_font_close(s_font); s_font = NULL;
    enum { FONT_LOAD_FAILED, FONT_READER_FAILED, FONT_SAVE_FAILED } failure = FONT_LOAD_FAILED;
    bool ready = open_active_font(candidate.font_path);
    if(index>0 && index<FOLIO_FONT_BUILTIN_COUNT) {
        if(!ready)s_font_repair_face=index;
        else if(s_font_repair_face==index)s_font_repair_face=0;
    }
    if (ready && had_reader) {
        failure = FONT_READER_FAILED;
        ready = reopen_font_reader(book, anchor, previous_cover);
    }
    if (ready) {
        failure = FONT_SAVE_FAILED;
        if (folio_settings_save(&candidate)) {
            s_settings = candidate;
            if (had_reader) marks_open();
            show_view(s_fonts_return, true); return;
        }
    }
    // Keep s_settings unchanged, so an unrelated later save cannot accidentally
    // persist this failed selection. Roll back the actual face independently.
    folio_reader_close(s_reader); s_reader = NULL;
    folio_font_close(s_font); s_font = NULL;
    if (folio_power_shutdown_pending()) { emergency_shutdown(); return; }
    bool restored_font = open_active_font(previous_font);
    if (!restored_font && strcmp(previous_font, FOLIO_FONT_BUILTIN_PATH))
        (void)open_active_font(FOLIO_FONT_BUILTIN_PATH);
    bool restored_reader = !had_reader || reopen_font_reader(book, anchor, previous_cover);
    if (had_reader && restored_reader) marks_open();
    if (!s_font) {
        show_error("字体切换未完成，原选择已保留。当前字体无法加载，请重试或重新启动。", s_fonts_return); return;
    }
    if (!restored_font) {
        show_error(restored_reader ? "原字体暂时无法加载，现临时使用内置宋体。记住的字体选择未改变。" :
            "原字体暂时无法加载，现临时使用内置宋体，原选择未改变。书籍未能打开，请返回书架重试。", s_fonts_return); return;
    }
    if (!restored_reader) {
        show_error("原字体选择已保留，但书籍未能重新打开。请返回书架重试。", s_fonts_return); return;
    }
    const char* message = failure == FONT_SAVE_FAILED ? "字体选择未能保存，已恢复原字体和阅读位置。" :
        failure == FONT_READER_FAILED ? "新字体未能完成阅读排版，已恢复原字体和阅读位置。" :
        !strcmp(candidate.font_path, FOLIO_FONT_BUILTIN_PATH) ? "内置宋体未能加载，已恢复原字体。" :
        folio_font_is_builtin_path(candidate.font_path) ? "配套字体未能加载。可在字体列表点“修复”重新下载，或检查 TF 卡上的 folio-fonts 目录。" :
        "无法加载这款字体，已恢复原字体。请检查 TF 卡和 TrueType glyf 字体文件。";
    show_error(message, s_fonts_return);
}
static void emergency_shutdown(void) {
    static bool files_closed;
    // Nonblocking: PMU poll continues, but no font/card/network teardown while
    // the online worker can still hold a descriptor or the final install lock.
    atomic_fetch_or(&s_online_safety,ONLINE_CANCEL);
    if(!online_quiesce())return;
    if (!files_closed) {
        if(!folio_weread_stop() || !folio_transfer_stop())return;
        files_closed = true;
        // PMU shutdown has a deadline. A failed write must not wait for a modal
        // acknowledgement, redraw the display, or prevent the readiness reply.
        activity_track(false, false);
        if (s_reader != NULL && !s_card_detaching && !read_pico_sd_media_lost() && !folio_reader_save(s_reader))
            ESP_LOGE(TAG, "emergency progress save failed: %s", folio_reader_error(s_reader));
        close_reader(); (void)catalog_save(); catalog_close(); activity_close(); folio_cover_clear_cache(); folio_font_close(s_font); s_font = NULL;
        esp_err_t error = read_pico_sd_sync();
        if (error != ESP_OK) ESP_LOGE(TAG, "emergency card sync failed: %s", esp_err_to_name(error));
    }
    (void)folio_power_finish_shutdown(&s_hw);
}
static void refresh_locked_time(void* context) {
    (void)context;
    if(!s_font || folio_power_shutdown_pending() || (s_card_ready && !read_pico_sd_check_retained()))return;
    int64_t idle=s_last_activity;
    draw_lock(false);present(false);s_last_activity=idle;
}
static void suspend_device(bool shutdown) {
    s_turn_input = (turn_input_t){0};
    if(s_card_detaching || (s_card_ready && read_pico_sd_media_lost())){(void)handle_card_lost();return;}
    if (!stop_transfer()) {
        s_suspend_pending = true;
        s_suspend_power_off = shutdown;
        if (s_view == VIEW_TRANSFER) defer_transfer_exit(VIEW_TRANSFER);
        return;
    }
    s_suspend_pending=false;s_online_wifi_setup=false;
    view_t wake_view=s_view;
    if(wake_view==VIEW_TRANSFER || wake_view==VIEW_WEREAD || wake_view==VIEW_WIFI || wake_view==VIEW_WIFI_EDIT || wake_view==VIEW_TIME)wake_view=VIEW_SYSTEM;
    if (!s_hw.pmu_ready) { show_error("电源管理器未就绪，无法进入低功耗状态。", s_view); return; }
    if (folio_power_poll() == FOLIO_POWER_SHUTDOWN_NOW) { emergency_shutdown(); return; }
    (void)apply_pending_reflow(false);
    if (!save_reader()) return;
    activity_record_book();
    if (!activity_flush()) {
        show_error("阅读统计尚未保存，请检查 TF 卡后再锁屏或关机。当前记录仍保留在内存中。", s_view); return;
    }
    if(!catalog_save()) {show_error("书架记录尚未保存，请检查 TF 卡后再锁屏。",s_view);return;}
    if(wake_view==VIEW_SYSTEM) {
        wr_clear_selection();
        s_wr_reader_path[0]=s_wr_open_path[0]=0;
        s_wr_open_pending=false;
    }
    activity_track(false,false);
    if (s_font == NULL) {
        epd_hl_set_all_white(&s_hw.hl);
        folio_gfx_text(fb(), 48, 156, 3, shutdown ? "POWER OFF" : "LOCKED", 0x00);
        folio_gfx_text(fb(), 48, 256, 2, "PRESS POWER TO WAKE", 0x00);
        present(true);
    } else {
        bool image_wallpaper = draw_lock(shutdown);
        if (folio_power_shutdown_pending()) { emergency_shutdown(); return; }
        present_frame(true, image_wallpaper);
    }
    if(!shutdown) {
        // Reader/activity/catalog saves above already fflush+fsync their records.
        // read_pico_sd_sync() UNMOUNTS the volume: never use it with live handles.
        activity_track(false,false); // Keeping the page visible must not time the sleep.
        ESP_LOGI(TAG,"Light lock: retaining mounted card, reader and font");
        bool timed_out=false;
        uint16_t minutes=s_settings.auto_shutdown_enabled?s_settings.auto_shutdown_minutes:0;
        esp_err_t error=folio_power_lock_timed(&s_hw,
            FOLIO_LOCK_STYLE(&s_settings)==2?refresh_locked_time:NULL,NULL,minutes,&timed_out);
        s_shake_configured=false;s_next_shake_poll=0;
        folio_motion_reset(&s_shake_detector);
        if(folio_power_shutdown_pending()){emergency_shutdown();return;}
        s_last_activity=esp_timer_get_time();
        if(s_card_ready && !read_pico_sd_check_retained()){
            (void)handle_card_lost();
            if(error==ESP_OK && timed_out && !s_card_detaching)suspend_device(true);
            return;
        }
        if(error==ESP_OK && timed_out) {
            ESP_LOGI(TAG,"Light lock: auto shutdown after %u minutes",(unsigned)minutes);
            // Reuse the saved, rendered, unmounted shutdown path, never cut power here.
            suspend_device(true);return;
        }
        if(error==ESP_OK){ESP_LOGI(TAG,"Light lock: resumed without reboot");show_view(wake_view,true);}
        else show_error("锁屏待机未能完成，已恢复界面。",wake_view);
        return;
    }
    close_reader(); catalog_close(); activity_close(); folio_cover_clear_cache(); folio_font_close(s_font); s_font = NULL;
    esp_err_t error = read_pico_sd_sync();
    if (error == ESP_OK) error = folio_power_suspend(&s_hw, shutdown);
    if (folio_power_shutdown_pending()) { emergency_shutdown(); return; }
    ESP_LOGW(TAG, "power-down did not complete: %s", esp_err_to_name(error));
    load_card(true, true);
    if (s_font != NULL) show_error("设备未能进入低功耗状态，已恢复阅读。", s_reader ? VIEW_READING : VIEW_LIBRARY);
}
static void enter_fonts(void) { s_fonts_return = s_view; scan_fonts(); s_list_page = 0; show_view(VIEW_FONTS, true); }
static void tools_action(int row) {
    switch (row) {
        case 0: show_view(VIEW_READING, false); break;
        case 1: {
            size_t chapter = folio_reader_current_chapter(s_reader);
            s_list_page = chapter == SIZE_MAX ? 0 : chapter / list_rows(); show_view(VIEW_TOC, true); break;
        }
        case 2:
            if (!folio_reader_toggle_bookmark(s_reader)) show_error(folio_reader_error(s_reader), VIEW_TOOLS);
            else show_view(VIEW_TOOLS, false);
            break;
        case 3: s_list_page = 0; show_view(VIEW_BOOKMARKS, true); break;
        case 4: open_progress_sync(); break;
        case 5: s_settings_tab = 0; s_settings_return = VIEW_TOOLS; show_view(VIEW_SETTINGS, true); break;
        case 6: enter_fonts(); break;
        case 7: show_library(); break;
        case 8: show_view(VIEW_READING, true); break;
    }
}
#include "folio_manage.inc"
#include "folio_weread_ui.inc"
#include "folio_wr_notes_ui.inc"
#include "folio_setup.inc"
#include "folio_online_ui.inc"
static void load_wallpapers(void) {
    char error[128];
    bool (*list)(size_t,folio_storage_entry_t*,size_t,size_t*,size_t*,char*,size_t) =
        s_overlay_picker ? folio_storage_overlays : folio_storage_wallpapers;
    if(!list(s_wallpaper_page*7,s_file_entries,7,&s_wallpaper_count,&s_wallpaper_total,error,sizeof(error))){
        show_error(error,VIEW_HOME_SETTINGS);return;
    }
    bool selected = s_overlay_picker ? folio_storage_overlay_load(s_wallpaper_path,sizeof(s_wallpaper_path))
                                     : folio_storage_wallpaper_load(s_wallpaper_path,sizeof(s_wallpaper_path));
    if(!selected)s_wallpaper_path[0]=0;
    show_view(VIEW_WALLPAPERS,true);
}
static void select_wallpaper(const char* path) {
    char error[192] = {0};
    folio_wallpaper_image_t image = {0};
    if (folio_main_io_cancelled()) { emergency_shutdown(); return; }
    show_busy(s_overlay_picker ? "正在适配透明书封" : "正在适配壁纸，请稍候");
    if (!folio_storage_lock(2000)) {
        show_error("TF 卡正忙，图片尚未更改，请稍后重试。", VIEW_WALLPAPERS);
        return;
    }
    bool saved = false;
    if (folio_storage_validate_parent(path, error, sizeof(error))) {
        if (s_overlay_picker) {
            saved = folio_wallpaper_decode_overlay(path, epd_height(), epd_width(),
                                                  &image, error, sizeof(error)) &&
                folio_storage_overlay_save_prepared(path, image.pixels, image.width, image.height,
                                                   error, sizeof(error));
        } else {
            saved = folio_wallpaper_decode_cropped(path, 684, 1216, &image, error, sizeof(error)) &&
                folio_storage_wallpaper_save_prepared(path, image.pixels, image.width, image.height,
                                                     error, sizeof(error));
        }
    }
    folio_wallpaper_image_free(&image);
    folio_storage_unlock();
    if (folio_power_shutdown_pending()) { emergency_shutdown(); return; }
    if (!saved) {
        const char* message = error[0] == '[' ? strchr(error, ']') : NULL;
        if (message) { ++message; while (*message == ' ') ++message; }
        else message = error;
        show_error(*message ? message : "图片未能完成处理，请检查 TF 卡后重试。", VIEW_WALLPAPERS);
        return;
    }
    snprintf(s_wallpaper_path, sizeof(s_wallpaper_path), "%s", path);
    folio_settings_t candidate = s_settings;
    candidate.keep_page_on_lock = s_overlay_picker ? (candidate.keep_page_on_lock & 12u) | 1u :
                                                     (candidate.keep_page_on_lock & 3u) | (2u << 2);
    if (!folio_settings_save(&candidate)) {
        show_error(s_overlay_picker ? "书封已选择，锁屏样式尚未保存，请重试。" :
                   "壁纸已选择，关机样式尚未保存，请重试。", VIEW_WALLPAPERS);
        return;
    }
    s_settings = candidate;
    s_lock_preview_return = VIEW_WALLPAPERS;
    s_lock_preview_off = !s_overlay_picker;
    show_view(VIEW_LOCK_PREVIEW, true);
}
static void go_back(void) {
    if(online_setup_back())return;
    if(online_active() && s_view!=VIEW_OFF_CONFIRM) {
        (void)online_leave(s_download_face?VIEW_FONTS:VIEW_DEVICE);return;
    }
    if(setup_back())return;
    if(s_view==VIEW_WR_NOTES){marks_back();return;}
    if(s_view==VIEW_WEREAD){weread_back();return;}
    if(manage_back())return;
    switch(s_view) {
        case VIEW_SETTINGS: show_view(s_settings_return,true); break;
        case VIEW_FONTS: show_view(s_fonts_return,true); break;
        case VIEW_SYSTEM: show_root(VIEW_HOME); break;
        case VIEW_HOME_SETTINGS: show_view(VIEW_SYSTEM,true); break;
        case VIEW_WALLPAPERS:show_view(VIEW_HOME_SETTINGS,true);break;
        case VIEW_ERROR: show_view(s_error_return,true); break;
        case VIEW_OFF_CONFIRM:s_suspend_pending=false;show_view(s_power_return,true);break;
        case VIEW_BOOKMARK_DELETE: show_view(VIEW_BOOKMARKS,true); break;
        default: show_view(s_reader?VIEW_READING:VIEW_LIBRARY,true); break;
    }
}
static void handle_tap(int x,int y) {
    screen_to_view(&x,&y);
    if(x<0 || x>=width() || y<0 || y>=height())return;
    activity_track(s_view==VIEW_READING,true);
    if(online_active() && s_view!=VIEW_OFF_CONFIRM) {
        if(hit(back_rect(),x,y)){(void)online_leave(s_download_face?VIEW_FONTS:VIEW_DEVICE);return;}
        if(s_view==VIEW_UPDATE)online_tap(x,y);
        else if(s_view==VIEW_ERROR && hit(done_rect(),x,y))(void)online_leave(s_download_face?VIEW_FONTS:VIEW_DEVICE);
        return;
    }
    if(s_view==VIEW_OFF_CONFIRM) {
        if(hit(back_rect(),x,y) || hit((EpdRect){48,984,588,96},x,y))go_back();
        else if(hit(done_rect(),x,y))suspend_device(true);
        return;
    }
    if(!s_font) {
        if(s_view==VIEW_TRANSFER) {if(hit(back_rect(),x,y) || hit(done_rect(),x,y))manage_back();}
        else if(s_view==VIEW_FORMAT_CONFIRM || s_view==VIEW_FORMAT_FINAL) {
            if(hit(back_rect(),x,y) || hit((EpdRect){48,984,588,96},x,y)){s_format_armed=false;show_view(VIEW_HOME,true);}
            else if(hit(done_rect(),x,y)) {
                if(s_view==VIEW_FORMAT_CONFIRM){s_format_armed=true;show_view(VIEW_FORMAT_FINAL,true);}
                else format_card();
            }
        }
        else if(hit((EpdRect){48,984,588,96},x,y) && s_card_ready)enter_transfer();
        else if(hit((EpdRect){48,984,588,96},x,y) && card_needs_format()){s_format_armed=false;show_view(VIEW_FORMAT_CONFIRM,true);}
        else if(hit(done_rect(),x,y))load_card(true,true);
        return;
    }
    if(s_view==VIEW_LOCK_PREVIEW){show_view(s_lock_preview_return,true);return;}
    if(s_view==VIEW_HOME || s_view==VIEW_LIBRARY || s_view==VIEW_SYSTEM) {
        int nav=root_nav_hit(x,y);
        const view_t roots[]={VIEW_HOME,VIEW_LIBRARY,VIEW_SYSTEM};
        if(nav>=0) {if(s_view!=roots[nav])show_root(roots[nav]);return;}
    }
    if(s_view!=VIEW_HOME && s_view!=VIEW_SYSTEM && s_view!=VIEW_LIBRARY && s_view!=VIEW_READING && s_view!=VIEW_TOOLS && hit(back_rect(),x,y)) { go_back(); return; }
    if(s_view==VIEW_ERROR) { if(hit(done_rect(),x,y))go_back(); return; }
    if(setup_tap(x,y))return;
    if(manage_tap(x,y))return;
    if(s_view==VIEW_WR_NOTES){marks_tap(x,y);return;}
    if(s_view==VIEW_WEREAD){weread_tap(x,y);return;}
    if(s_view==VIEW_BOOKMARK_DELETE) {
        if(hit((EpdRect){48,984,588,96},x,y))go_back();
        else if(hit(done_rect(),x,y)) {
            if(!folio_reader_delete_bookmark(s_reader,s_pending_bookmark))show_error(folio_reader_error(s_reader),VIEW_BOOKMARKS);
            else {
                size_t count=folio_reader_bookmark_count(s_reader);
                if(s_list_page && s_list_page*list_rows()>=count)--s_list_page;
                show_view(VIEW_BOOKMARKS,true);
            }
        }
        return;
    }
    if(s_view==VIEW_HOME) {
        if(hit(home_continue_rect(),x,y)) {open_recent(0);return;}
        for(unsigned i=0;i<folio_activity_recent_count(s_activity);++i)
            if(hit(home_recent_rect(i),x,y)){open_recent(i);return;}
    } else if(s_view==VIEW_HOME_SETTINGS) {
        if(hit(power_tab_rect(1),x,y)){s_settings_tab=1;s_settings_return=VIEW_SYSTEM;show_view(VIEW_SETTINGS,true);return;}
        uint8_t old_chart=s_settings.home_chart,old_style=s_settings.keep_page_on_lock;
        EpdRect chart = appearance_chart_rect();
        int chart_choice = ui_segment_hit(chart.x, chart.y + chart.height / 2, chart.width, 2, x, y);
        if (chart_choice >= 0) s_settings.home_chart = chart_choice;
        for (int off = 0; off < 2; ++off) {
            if (hit(appearance_preview_rect(off), x, y)) {
                s_lock_preview_return = VIEW_HOME_SETTINGS;
                s_lock_preview_off = off;
                show_view(VIEW_LOCK_PREVIEW, true);
                return;
            }
            if (hit(appearance_picker_rect(off), x, y)) {
                s_overlay_picker = !off;
                s_wallpaper_page = 0;
                load_wallpapers();
                return;
            }
            EpdRect group = appearance_style_rect(off);
            for (int i = 0; i < 3; ++i) {
                if (!hit(ui_segment_rect(group, 3, i), x, y)) continue;
                if (off) s_settings.keep_page_on_lock = (old_style & 3u) | (i << 2);
                else s_settings.keep_page_on_lock = (old_style & 12u) | i;
            }
        }
        if(old_chart==s_settings.home_chart && old_style==s_settings.keep_page_on_lock)return;
        if(!folio_settings_save(&s_settings))show_error("设置尚未保存，请重试。",VIEW_HOME_SETTINGS);
        else show_view(VIEW_HOME_SETTINGS,false);
    } else if(s_view==VIEW_WALLPAPERS) {
        if (s_overlay_picker && s_wallpaper_path[0] && hit((EpdRect){48,996,588,76},x,y)) {
            char error[144] = {0};
            if (folio_storage_overlay_clear(error,sizeof(error))) {
                s_wallpaper_path[0] = 0;
                show_view(VIEW_WALLPAPERS,false);
            } else show_error(*error ? error : "书封未能清除，请重试。",VIEW_WALLPAPERS);
            return;
        }
        int row=list_hit(x,y);
        if(row>=0 && (size_t)row<s_wallpaper_count){
            select_wallpaper(s_file_entries[row].path);return;
        }
        int direction=footer_hit(x,y);
        if(direction==0 && s_wallpaper_page){--s_wallpaper_page;load_wallpapers();}
        else if(direction==2 && (s_wallpaper_page+1)*7<s_wallpaper_total){++s_wallpaper_page;load_wallpapers();}
    } else if(s_view==VIEW_LIBRARY) {
        if(hit(library_tool(0),x,y)){show_view(VIEW_CATALOG,true);return;}
        int mode=-1;
        if(hit(library_tool(1),x,y))mode=0;
        else if(hit(library_tool(2),x,y))mode=1;
        if(mode>=0) {
            if(s_settings.library_list!=(uint8_t)mode) {
                const size_t first=s_shelf_page*library_page_size();
                s_settings.library_list=(uint8_t)mode;
                s_shelf_page=first/library_page_size();
                if(!folio_settings_save(&s_settings))show_error("书架视图已切换，但未能保存。",VIEW_LIBRARY);
                else show_view(VIEW_LIBRARY,true);
            }
            return;
        }
        if(hit((EpdRect){32,1004,128,96},x,y))move_list(-1);
        else if(hit((EpdRect){524,1004,128,96},x,y))move_list(1);
        else if(!s_shelf_count && hit((EpdRect){174,704,336,96},x,y)) {
            if(s_book_count)show_view(VIEW_CATALOG,true);
            else if(rescan_library())show_view(VIEW_LIBRARY,true);
        }
        else { int row=library_hit(x,y);size_t i=s_shelf_page*library_page_size()+(size_t)(row<0?0:row);
            if(row>=0 && i<s_shelf_count)open_book_absolute(s_shelf_indexes[i],true); }
    } else if(s_view==VIEW_READING) {
        if(s_note_open){note_tap(x,y);return;}
        if(marks_reading_tap(x,y,false))return;
        const char* note=s_reader_cover?NULL:folio_reader_note_at(s_reader,x,y);
        if(note){
            if(!note_open(note)){
                s_reader_notice="注释暂不可用";
                s_reader_notice_until=esp_timer_get_time()+2000000;
            }
            show_view(VIEW_READING,false);return;
        }
        int w=width(), h=height();
        if (x>=w/3 && x<2*w/3 && y>=h/3 && y<2*h/3) {
            show_view(VIEW_TOOLS,true);
            return;
        }
        bool second_half = tap_layout_vertical(s_settings.tap_layout) ? y>=h/2 : x>=w/2;
        turn_page(second_half == tap_next_second_half(s_settings.tap_layout));
    } else if(s_view==VIEW_TOOLS) {
        int top=width()>height()?202:480;
        if(folio_reader_wr_native(s_reader) && hit(mark_menu_rect(),x,y)){marks_list(0);return;}
        if(y<top || hit((EpdRect){56,top+24,width()-316,116},x,y) || hit(resume_rect(),x,y)) {tools_action(0);return;}
        const int actions[]={1,3,2,4,5,6};
        for(unsigned i=0;i<6;++i)if(hit(tool_rect(i),x,y)){tools_action(actions[i]);return;}
        if(hit(tool_bottom(0),x,y))tools_action(7);
        else if(hit(tool_bottom(1),x,y))tools_action(8);
    } else if(s_view==VIEW_TOC || s_view==VIEW_BOOKMARKS || s_view==VIEW_FONTS) {
        int bottom=footer_hit(x,y), row=list_hit(x,y);
        if(bottom==0 || bottom==2) {move_list(bottom==0?-1:1);return;}
        if(row<0)return;
        size_t index=s_list_page*list_rows()+(size_t)row;
        if(s_view==VIEW_FONTS) {
            if (index>=s_font_count) return;
            bool available=font_action_available(index);
            EpdRect command=resource_action(list_row_rect(row));
            if (available && x>=command.x-16 && x<command.x) return;
            if(available && hit(command,x,y)) {
                s_download_face=index;s_update_local=false;s_online_message[0]=0;
                s_online_confirm=false;memset(&s_online_snapshot,0,sizeof(s_online_snapshot));
                show_view(VIEW_UPDATE,true);
            } else select_font(index);
            return;
        }
        size_t count=s_view==VIEW_TOC?folio_reader_chapter_count(s_reader):folio_reader_bookmark_count(s_reader);
        if(index>=count)return;
        if(s_view==VIEW_BOOKMARKS) {
            EpdRect command=ui_list_action_rect(list_row_rect(row));
            if(hit(command,x,y)) {s_pending_bookmark=index;show_view(VIEW_BOOKMARK_DELETE,true);return;}
            if(x>=command.x-16)return;
        }
        show_busy("正在定位阅读位置"); (void)folio_font_set_size(s_font,s_settings.font_size);
        bool okay=s_view==VIEW_TOC?folio_reader_jump_chapter(s_reader,index):folio_reader_jump_bookmark(s_reader,index);
        if(okay)show_view(VIEW_READING,true); else show_error(folio_reader_error(s_reader),VIEW_READING);
    } else if(s_view==VIEW_JUMP) {
        if(hit(done_rect(),x,y)) {
            show_busy("正在定位阅读位置"); (void)folio_font_set_size(s_font,s_settings.font_size);
            if(folio_reader_seek_percent(s_reader,s_jump_percent))show_view(VIEW_READING,true);
            else show_error(folio_reader_error(s_reader),VIEW_READING);
            return;
        }
        if(hit((EpdRect){40,432,604,96},x,y)) {
            int position=(x-48)*100/588; unsigned percent=position<0?0:position>100?100:(unsigned)position;
            if(percent!=s_jump_percent){s_jump_percent=percent;show_view(VIEW_JUMP,false);}return;
        }
        const int steps[]={-10,-1,1,10};
        for(unsigned i=0;i<4;++i)if(hit(jump_step(i),x,y)) {
            int value=(int)s_jump_percent+steps[i]; unsigned percent=value<0?0:value>100?100:(unsigned)value;
            if(percent!=s_jump_percent){s_jump_percent=percent;show_view(VIEW_JUMP,false);}return;
        }
    } else if(s_view==VIEW_SETTINGS) {
        if(hit((EpdRect){48,216,588,96},x,y)) {
            if(s_settings_tab==1){if(hit(power_tab_rect(0),x,y))show_view(VIEW_HOME_SETTINGS,true);return;}
            for(unsigned i=0;i<3;++i)if(hit(reading_choice(216,i),x,y) && s_settings_tab!=reading_tabs[i]){
                s_settings_tab=reading_tabs[i];show_view(VIEW_SETTINGS,true);break;
            }
            return;
        }
        if(!s_settings_tab) {
            if(hit(type_preview_rect(),x,y)){enter_fonts();return;}
            if (folio_font_has_weight(s_font)) {
                if(hit(setting_step(4,-1),x,y)){change_setting(16,-1);return;}
                if(hit(setting_step(4,1),x,y)){change_setting(16,1);return;}
            }
            for(int i=0;i<4;++i) {
                if(hit(setting_step(i,-1),x,y)){change_setting(i,-1);return;}
                if(hit(setting_step(i,1),x,y)){change_setting(i,1);return;}
            }
            bool indent=FOLIO_FIRST_LINE_INDENT(&s_settings);int t=toggle_hit(TYPE_INDENT_Y,x,y,indent);
            if(t>=0 && t!=(int)indent)change_setting(4,t?1:-1);
        } else if(s_settings_tab==1) {
            for(int i=0;i<2;++i) {
                if(hit(setting_step(i,-1),x,y)){change_setting(5+i,-1);return;}
                if(hit(setting_step(i,1),x,y)){change_setting(5+i,1);return;}
            }
            int t=toggle_hit(POWER_RESUME_Y,x,y,s_settings.auto_resume);
            if(t>=0){if(t!=(int)(s_settings.auto_resume!=0))change_setting(7,1);return;}
            t=toggle_hit(POWER_SHUTDOWN_Y,x,y,s_settings.auto_shutdown_enabled);
            if(t>=0){if(t!=(int)(s_settings.auto_shutdown_enabled!=0))change_setting(14,1);return;}
            for(unsigned i=0;i<AUTO_SHUTDOWN_CHOICES;++i)if(hit(auto_shutdown_choice(i),x,y)){
                change_setting(15,(int)i);return;
            }
        } else {
            if(s_settings_tab==3) {
                folio_settings_t choice=s_settings;
                static const folio_tap_layout_t layouts[2][2] = {
                    {FOLIO_TAP_NEXT_LEFT, FOLIO_TAP_NEXT_RIGHT},
                    {FOLIO_TAP_NEXT_TOP, FOLIO_TAP_NEXT_BOTTOM}
                };
                bool vertical=tap_layout_vertical(choice.tap_layout);
                bool second=tap_next_second_half(choice.tap_layout);
                for (unsigned col=0; col<2; ++col) {
                    if (hit(turn_choice(0,col),x,y)) vertical=col;
                    if (hit(turn_choice(1,col),x,y)) second=col;
                }
                choice.tap_layout=layouts[vertical][second];
                int shake=toggle_hit(TURN_SHAKE_Y,x,y,choice.shake_next);
                if(shake>=0)choice.shake_next=shake;
                for(unsigned i=0;i<FOLIO_TURN_COUNT;++i)
                    if(hit(animation_choice(i),x,y))choice.page_animation=(uint8_t)i;
                if(choice.tap_layout!=s_settings.tap_layout || choice.shake_next!=s_settings.shake_next ||
                   choice.page_animation!=s_settings.page_animation) {
                    if(!folio_settings_save(&choice))show_error("翻页设置未能保存，请重试。",VIEW_SETTINGS);
                    else {s_settings=choice;show_view(VIEW_SETTINGS,false);}
                }
                return;
            }
            for(unsigned i=0;i<FOLIO_READ_ORIENTATION_COUNT;i++)if(hit(orientation_choice(i),x,y)) {
                if(i==s_settings.read_orientation)return;
                folio_settings_t choice=s_settings;
                choice.read_orientation=i;
                if(!folio_settings_save(&choice)){show_error("阅读方向未能保存，请重试。",VIEW_SETTINGS);return;}
                if(s_reader && (s_settings.read_orientation>=FOLIO_READ_LEFT)!=(i>=FOLIO_READ_LEFT))
                    s_reflow_pending=true;
                s_settings=choice;
                show_view(VIEW_SETTINGS,false);
                return;
            }
            int t=toggle_hit(DISPLAY_FOOTER_Y,x,y,!s_settings.footer_hidden);
            if(t>=0){if(t!=(int)!s_settings.footer_hidden)change_setting(9,1);return;}
            for(unsigned i=0;i<2;++i) {
                if(hit(toggle_rect(DISPLAY_MODE_Y,i!=0),x,y)){change_setting(10,(int)i);return;}
                if(hit(toggle_rect(DISPLAY_SCOPE_Y,i!=0),x,y)){change_setting(11,(int)i);return;}
            }
            for(unsigned i=0;i<3;++i) {
                if(hit(ui_segment_target(48, DISPLAY_LINE_Y, 588, 3, i),x,y)){change_setting(12,(int)i);return;}
                if(hit(ui_segment_target(48, DISPLAY_SHADE_Y, 588, 3, i),x,y)){change_setting(13,(int)i);return;}
            }
        }
    } else if(s_view==VIEW_SYSTEM) {
        if(hit((EpdRect){48,936,282,96},x,y)){suspend_device(false);return;}
        if(hit((EpdRect){354,936,282,96},x,y)){show_view(VIEW_OFF_CONFIRM,true);return;}
        for(unsigned row=0;row<5;++row)if(hit(system_row(row),x,y)) {
            if(row==0){s_settings_tab=0;s_settings_return=VIEW_SYSTEM;show_view(VIEW_SETTINGS,true);}
            else if(row==1)enter_transfer();
            else if(row==2){s_wr_reader_path[0]=0;enter_weread();}
            else if(row==3)show_view(VIEW_HOME_SETTINGS,true);
            else show_view(VIEW_DEVICE,true);
            return;
        }
    }
}
static int key_at(int x,int y) {return y>=KEY_AREA_TOP && x>=0 && x<KEY_AREA_WIDTH?x/KEY_PITCH:-1;}

// Resolve against the reading layout, never against a link on a later page.
enum { TURN_PREVIOUS = -1, TURN_IGNORE, TURN_NEXT, TURN_MENU };
static int queued_turn(turn_gesture_t g) {
    int first = key_at(g.sx, g.sy), last = key_at(g.x, g.y);
    if (first >= 0 || last >= 0) {
        if (first != last) return TURN_IGNORE;
        return first == 1 ? TURN_MENU : first == 2 ? TURN_NEXT : TURN_PREVIOUS;
    }
    int sx = g.sx, sy = g.sy, x = g.x, y = g.y;
    screen_to_view(&sx, &sy);
    screen_to_view(&x, &y);
    if (x < 0 || x >= width() || y < 0 || y >= height()) return TURN_IGNORE;
    if (abs(x-sx) >= 100 && abs(y-sy) < 80) return x < sx ? TURN_NEXT : TURN_PREVIOUS;
    if (abs(x-sx) >= 36 || abs(y-sy) >= 36) return TURN_IGNORE;
    if (g.held || (x >= width()/3 && x < 2*width()/3 && y >= height()/3 && y < 2*height()/3))
        return TURN_MENU;
    bool second = tap_layout_vertical(s_settings.tap_layout) ? y >= height()/2 : x >= width()/2;
    return second == tap_next_second_half(s_settings.tap_layout) ? TURN_NEXT : TURN_PREVIOUS;
}

static bool consume_turn_input(int64_t now) {
    turn_input_t* in = &s_turn_input;
    if (!in->count && !in->pressed) return false;
    if (s_view != VIEW_READING || !s_reader || s_note_open || marks_selecting() || s_ignore_until_release ||
        s_suspend_pending || s_card_detaching || read_pico_sd_media_lost()) {
        *in = (turn_input_t){0};
        return false;
    }
    if (in->pressed) {
        cst836u_touch_t touch;
        if (now - in->started >= 8000000) {
            in->pressed = false;
            s_ignore_until_release = true;
            return true;
        }
        if (cst836u_read(s_hw.touch, &touch) == ESP_OK) sample_turn_touch(&touch, now);
    }
    if (!in->count) return true;
    int action = queued_turn(in->queue[0]);
    if (action == TURN_MENU) {
        s_ignore_until_release = in->pressed;
        *in = (turn_input_t){0};
        show_view(VIEW_TOOLS, true);
        return true;
    }
    // Crossing the cover boundary needs its own refresh.
    unsigned limit = s_reader_cover ? 1 : in->count;
    if (action == TURN_PREVIOUS && !s_reader_cover) {
        uint32_t page = folio_reader_page_number(s_reader);
        if (page > 1 && limit >= page) limit = page - 1;
    }
    unsigned n = 1;
    while (n < limit && queued_turn(in->queue[n]) == action) ++n;
    in->count -= n;
    memmove(in->queue, in->queue + n, in->count * sizeof(in->queue[0]));
    if (action != TURN_IGNORE) {
        activity_track(true, true);
        turn_pages(action == TURN_NEXT, n);
    }
    return true;
}
static void handle_screen_press(int x,int y,bool held) {
    if(held && s_view==VIEW_READING &&
       hit((EpdRect){0,0,epd_height(),epd_width()},x,y)) {
        int vx=x,vy=y;screen_to_view(&vx,&vy);
        if(!marks_reading_tap(vx,vy,true))show_view(VIEW_TOOLS,true);
    } else handle_tap(x,y);
}
static void handle_key(int key,bool held) {
    activity_track(s_view==VIEW_READING,true);
    if(online_active() && s_view!=VIEW_OFF_CONFIRM) {
        if(key==1)(void)online_leave(s_download_face?VIEW_FONTS:VIEW_DEVICE);
        return;
    }
    if(held && key==1){show_view(s_view,true);return;}
    if(s_view==VIEW_WR_NOTES){
        if(key==1)marks_back();
        else if(s_marks && s_marks->mode==WR_LIST)marks_tap(key==0?96:588,1140);
        else if(s_marks && (s_marks->mode==WR_DETAIL || s_marks->mode==WR_SELECTION))marks_tap(key==0?128:558,484);
        return;
    }
    if(s_view==VIEW_READING && key==1 && marks_selecting()){
        s_marks->selecting=false;show_view(VIEW_READING,false);return;
    }
    if(s_view==VIEW_LOCK_PREVIEW){show_view(s_lock_preview_return,true);return;}
    if(s_view==VIEW_WALLPAPERS){
        if(key==1)go_back();
        else if(key==0 && s_wallpaper_page){--s_wallpaper_page;load_wallpapers();}
        else if(key==2 && (s_wallpaper_page+1)*7<s_wallpaper_total){++s_wallpaper_page;load_wallpapers();}
        return;
    }
    if(key==1 && (s_view==VIEW_OFF_CONFIRM || s_view==VIEW_BOOKMARK_DELETE)){go_back();return;}
    if(!s_font){if(s_view==VIEW_TRANSFER && key==1)manage_back();else load_card(true,true);return;}
    if(s_view==VIEW_HOME) {if(key==1)open_recent(0);else show_root(key==0?VIEW_LIBRARY:VIEW_SYSTEM);}
    else if(s_view==VIEW_READING) {
        if(s_note_open){
            if(key==1){s_note_open=false;show_view(VIEW_READING,false);}
            else if(key==2){note_tap(width()*3/4,height()/2);}
            else note_tap(width()/4,height()/2);
            return;
        }
        if(key==1)show_view(VIEW_TOOLS,true);else turn_page(key==2);
    }
    else if(s_view==VIEW_WEREAD){if(key==1)weread_back();else weread_page(key==0?-1:1);}
    else if(s_view==VIEW_LIBRARY || s_view==VIEW_TOC || s_view==VIEW_BOOKMARKS || s_view==VIEW_FONTS) {
        if(key==1){if(s_view==VIEW_LIBRARY)show_view(VIEW_SYSTEM,true);else go_back();}
        else move_list(key==0?-1:1);
    } else if(s_view==VIEW_FILES && key!=1)files_move(key==0?-1:1);
    else if(key==1)go_back();
    else if(s_view==VIEW_SETTINGS && s_settings_tab!=1){
        unsigned index=s_settings_tab==0?0:s_settings_tab==3?1:2;
        s_settings_tab=reading_tabs[(index+(key==2?1:2))%3];show_view(VIEW_SETTINGS,true);
    }
}
// Clock refresh is automatic, so it must not postpone the user's idle lock.
static void refresh_home_clock(void) {
    if(s_reader_notice && s_view==VIEW_READING && esp_timer_get_time()>=s_reader_notice_until){s_reader_notice=NULL;show_view(VIEW_READING,false);}
    uint32_t minute=folio_power_unix_time()/60;
    if(s_rail_clock_visible && s_view!=VIEW_TIME && s_font && minute!=s_rail_clock_minute) {
        const EpdRect strip={328,8,324,96};
        int64_t idle=s_last_activity;
        folio_gfx_fill_rect(fb(), strip, PAPER);draw_rail_clock();present_region(strip);
        s_last_activity=idle;
    }
    if(s_view==VIEW_READING && s_font && s_reader && !s_reader_cover && !s_settings.footer_hidden && !marks_selecting() &&
       minute!=s_reader_clock_minute) {
        int64_t idle=s_last_activity;
        folio_gfx_fill_rect(fb(), reader_clock_rect(), PAPER);
        draw_reader_clock();present_region(reader_clock_rect());
        s_last_activity=idle;
    }
    if(s_view==VIEW_HOME && s_font) {
        bool changed=minute!=s_home_clock_minute;
        int64_t now=esp_timer_get_time();
        // Battery also updates with an unset RTC; avoid redraws on every PMU poll.
        if(now<s_home_status_checked || now-s_home_status_checked>=30000000) {
            char power[48];folio_power_status(power,sizeof(power),s_settings.timezone_minutes);
            const char* battery=strrchr(power,' ');battery=battery?battery+1:"--%";
            changed=changed || strcmp(battery,s_home_battery)!=0;
            s_home_status_checked=now;
        }
        if(changed) {
            int64_t last=s_last_activity;
            refresh_home_header();
            s_last_activity=last;
        }
    }
}
#include "folio_debug.inc"

static bool idle_lock_due(bool pressed) {
    int64_t now=esp_timer_get_time();
    // A slow request need not emit progress; it is still active work.
    if(folio_weread_busy() || online_active()){s_last_activity=now;return false;}
    return !pressed && s_settings.idle_minutes && s_hw.pmu_ready &&
        now-s_last_activity>=(int64_t)s_settings.idle_minutes*60*1000000;
}

static void handle_power_event(folio_power_event_t event) {
    online_publish_safety();
    if(event==FOLIO_POWER_SHUTDOWN_NOW){emergency_shutdown();return;}
    if(event==FOLIO_POWER_LOCK){suspend_device(false);return;}
    if(event==FOLIO_POWER_OFF_REQUEST) {
        s_suspend_pending=false;
        if(online_active())online_cancel();
        // A long press still needs the existing voluntary-off confirmation.
        show_view(VIEW_OFF_CONFIRM,true);
    }
}
void app_main(void) {
    s_ui_task=xTaskGetCurrentTaskHandle();
    /* First line of every boot: why the device restarted and how much room is
     * left. A panic reset is what "生成 EPUB 后退回首页" usually looks like. */
    esp_reset_reason_t reset=esp_reset_reason();
    const char* reset_name=reset==ESP_RST_POWERON?"power-on":reset==ESP_RST_PANIC?"panic":
        reset==ESP_RST_INT_WDT?"int-wdt":reset==ESP_RST_TASK_WDT?"task-wdt":
        reset==ESP_RST_WDT?"wdt":reset==ESP_RST_BROWNOUT?"brownout":
        reset==ESP_RST_SW?"software":reset==ESP_RST_DEEPSLEEP?"deepsleep":
        reset==ESP_RST_EXT?"external":reset==ESP_RST_SDIO?"sdio":reset==ESP_RST_USB?"usb":"other";
    ESP_LOGW(TAG,"Boot: reset=%d(%s) internal=%u largest=%u psram=%u",(int)reset,reset_name,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    bool settings_loaded = folio_settings_load(&s_settings);
    s_catalog_options.filter=(folio_catalog_filter_t)(s_settings.reserved[0]&3);
    if(s_catalog_options.filter>FOLIO_CATALOG_UNREAD)s_catalog_options.filter=FOLIO_CATALOG_ALL;
    s_catalog_options.sort=(folio_catalog_sort_t)((s_settings.reserved[0]>>2)&3);
    esp_err_t error = read_pico_init(&s_hw);
    if (error != ESP_OK) { ESP_LOGE(TAG, "board init: %s", esp_err_to_name(error)); return; }
    folio_power_init();
    s_power_initialized=true;
    while (folio_power_shutdown_pending()) {
        emergency_shutdown();
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    epd_poweron(); epd_clear(); epd_poweroff();
    // load_card owns bounded, PMU-aware waiting and late probe completion.
    load_card(false, true);
#ifdef ESP_PLATFORM
    init_turn_sampler();
#endif
    folio_debug_init();
    if(!folio_update_confirm_boot(s_hw.touch_ready && s_hw.pmu_ready && !s_first_present))
        ESP_LOGW(TAG,"OTA boot verification is still pending");
    if (!settings_loaded && s_font != NULL) show_error("设备设置未能加载，暂时使用默认值。原有设备数据已保留。", s_reader ? VIEW_READING : VIEW_HOME);
    bool pressed = false, cancelled = false;
    int start_x = 0, start_y = 0, last_x = 0, last_y = 0;
    int64_t press_time = 0, next_power_poll = 0, next_card_poll = 0, next_activity_save = 0;
    for (;;) {
        int64_t now = esp_timer_get_time();
        if (folio_power_shutdown_pending()) {
            emergency_shutdown();
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        if (now >= next_power_poll) {
            next_power_poll = now + 250000;
            folio_power_event_t event=s_deferred_power;s_deferred_power=FOLIO_POWER_NONE;
            if(event==FOLIO_POWER_NONE)event=folio_power_poll();
            if(event!=FOLIO_POWER_NONE)pressed=false;
            handle_power_event(event);
            if(event==FOLIO_POWER_SHUTDOWN_NOW || folio_power_shutdown_pending())continue;
        }
        if(s_card_detaching || (s_card_ready && read_pico_sd_media_lost())) {
            pressed=false;
            if(!handle_card_lost() && online_active())refresh_online();
            read_pico_epd_service();
            vTaskDelay(pdMS_TO_TICKS(25));
            continue;
        }
        refresh_online();
        if(s_suspend_pending)suspend_device(s_suspend_power_off);
        folio_debug_poll();
        activity_track(s_view==VIEW_READING,false);
        // A lost release sample would otherwise merge every later tap into one
        // press and block background refreshes and the idle lock.
        if (pressed && now - press_time > 8000000) pressed = false;
        if (s_hw.touch_ready && !consume_turn_input(esp_timer_get_time())) {
            now = esp_timer_get_time();
            cst836u_touch_t touch = {0};
            if (read_ui_touch(&touch) == ESP_OK) {
                if (s_ignore_until_release) {
                    pressed = false;
                    if (!touch.touched) s_ignore_until_release = false;
                } else if (touch.touched) {
                    s_last_activity = now;
                    if (!pressed) { activity_track(s_view==VIEW_READING,true); start_x = touch.x; start_y = touch.y; press_time = now; cancelled = touch.count != 1; }
                    pressed = true;
                    if (touch.count != 1) cancelled = true;
                    last_x = touch.x; last_y = touch.y;
                } else if (pressed) {
                    pressed = false;
                    if (!cancelled) {
                        int first_key = key_at(start_x, start_y), last_key = key_at(last_x, last_y);
                        int sx=start_x,sy=start_y,ex=last_x,ey=last_y;
                        screen_to_view(&sx,&sy);
                        screen_to_view(&ex,&ey);
                        int dx=ex-sx,dy=ey-sy;
                        if (first_key >= 0 && last_key == first_key) handle_key(first_key, now - press_time >= 600000);
                        else if(first_key<0 && last_key<0 && s_view==VIEW_READING && now-press_time>=600000 &&
                                (abs(dx)>=36 || abs(dy)>=36) && !marks_selecting() && marks_reading_tap(sx,sy,true)){
                            if(marks_selecting())marks_reading_tap(ex,ey,false);
                        }
                        else if (first_key < 0 && last_key < 0 && abs(dx) < 36 && abs(dy) < 36)
                            handle_screen_press(last_x,last_y,now-press_time>=600000);
                        else if (first_key < 0 && last_key < 0 && abs(dx) >= 100 && abs(dy) < 80) {
                            if (s_view == VIEW_READING) turn_page(dx < 0);
                            else if (s_view == VIEW_LIBRARY || s_view == VIEW_TOC || s_view == VIEW_BOOKMARKS || s_view == VIEW_FONTS) move_list(dx < 0 ? 1 : -1);
                            else if(s_view==VIEW_FILES)files_move(dx<0?1:-1);
                        }
                    }
                    s_last_activity = esp_timer_get_time();
                }
            }
        }
        now = esp_timer_get_time();
        if (folio_power_shutdown_pending()) continue;
        if (now >= next_card_poll) {
            next_card_poll = now + 2000000;
            if(!s_card_ready)refresh_card_probe();
            read_pico_sd_info_t info;
            if (s_card_ready && (read_pico_sd_get_info(&info) != ESP_OK || !info.mounted)) {
                // Stop volume-owning workers before releasing reader/card state.
                if (!handle_card_lost()) continue;
            }
        }
        if(now>=next_activity_save && !online_active()) {
            next_activity_save=now+30000000;
            activity_record_book(); activity_flush(); (void)catalog_save();
        }
        bool touching = pressed || s_turn_input.pressed || s_turn_input.count;
        refresh_shake(touching,esp_timer_get_time());
        uint32_t utc;
        folio_utc_source_t source=folio_network_take_utc(&utc);
        if(source!=FOLIO_UTC_NONE) {
            bool saved=source==FOLIO_UTC_NTP ? folio_power_set_ntp_time(utc) : folio_power_set_time(utc);
            setup_time_received(saved);
            if(!saved)ESP_LOGW(TAG,"PMU time could not be saved");
        }
        if(!touching){refresh_reader_save();refresh_reader_pagination();refresh_home_clock();refresh_lock_preview();refresh_transfer_status();refresh_weread();refresh_setup();}
        if(!pressed && !s_ignore_until_release)refresh_library_covers();
        if (idle_lock_due(touching)) suspend_device(false);
        read_pico_epd_service();
        // Short taps must be sampled down and up; slower polling loses them.
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
