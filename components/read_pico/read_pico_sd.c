/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * SDMMC 探测、挂载、格式化。
 *
 * SDMMC probe, mount, and format.
 */

#include "read_pico_sd.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>

#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "read_pico_board.h"
#include "sdmmc_cmd.h"

#define SD_MOUNT_POINT "/sdcard"
#define SD_PIN_CLK GPIO_NUM_38
#define SD_PIN_CMD GPIO_NUM_42
#define SD_PIN_D0 GPIO_NUM_44

static const char* TAG = "sd_card";
static sdmmc_card_t* card;
static int probe_state;
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static bool media_invalidated;
static unsigned media_epoch;
static read_pico_sd_info_t cached_info;

// 失效只影响快照，消费者释放句柄前不得卸载卡。/ Invalidation changes snapshots only; consumers must close handles before unmount.
static void observe_media_locked(bool present) {
    if (!present && (cached_info.mounted || probe_state == 1)) media_invalidated = true;
    cached_info.present = present;
    if (!present || media_invalidated) {
        memset(&cached_info, 0, sizeof(cached_info));
        cached_info.present = present;
        cached_info.error = present ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
    }
}

bool read_pico_sd_media_lost(void) {
    portENTER_CRITICAL(&state_lock);
    bool lost = media_invalidated;
    portEXIT_CRITICAL(&state_lock);
    return lost;
}

// CD is on the IO expander, so the SDMMC controller always sees a card.
// Reject commands from old FAT handles until every owner has released them.
static esp_err_t card_transaction(int slot, sdmmc_command_t* command) {
    if (read_pico_sd_media_lost()) return ESP_ERR_NOT_FOUND;
    esp_err_t err = sdmmc_host_do_transaction(slot, command);
    esp_err_t status = err == ESP_OK ? command->error : err;
    if (status == ESP_ERR_TIMEOUT || status == ESP_ERR_NOT_FOUND) {
        portENTER_CRITICAL(&state_lock);
        if (cached_info.mounted && probe_state == 2) {
            media_invalidated = true;
            observe_media_locked(cached_info.present);
        }
        portEXIT_CRITICAL(&state_lock);
    }
    return read_pico_sd_media_lost() ? ESP_ERR_NOT_FOUND : err;
}

static void publish_info(const read_pico_sd_info_t* info) {
    bool present;
    bool detected = read_pico_sd_detect(&present) == ESP_OK;
    portENTER_CRITICAL(&state_lock);
    cached_info = *info;
    observe_media_locked(detected ? present : info->present);
    probe_state = 2;
    portEXIT_CRITICAL(&state_lock);
}

static void fill_info(read_pico_sd_info_t* info, esp_err_t mount_err) {
    memset(info, 0, sizeof(*info));
    info->present = true;  // Mount was attempted after a positive detect.
    info->error = mount_err;
    info->needs_format = info->present && mount_err == ESP_FAIL;
    if (mount_err != ESP_OK || card == NULL) return;

    info->mounted = true;
    info->needs_format = false;
    strlcpy(info->name, card->cid.name, sizeof(info->name));
    info->capacity_bytes = (uint64_t)card->csd.capacity * card->csd.sector_size;
    uint64_t total_bytes = 0;
    info->error = esp_vfs_fat_info(
        SD_MOUNT_POINT, &total_bytes, &info->free_bytes
    );
}

static void ensure_font_dirs(void) {
    if (mkdir("/sdcard/assets", 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir assets: %d", errno);
    }
    if (mkdir("/sdcard/assets/fonts", 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir assets/fonts: %d", errno);
    }
    if (mkdir("/sdcard/fonts", 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir fonts: %d", errno);
    }
}

static esp_err_t mount_card(bool format_if_failed) {
    if (card != NULL) return ESP_OK;

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    // 1-bit 只能靠提时钟换带宽。20MHz 默认对随机小读太慢，40MHz 多数卡能稳住。
    // / 1-bit only buys bandwidth by raising the clock. 20 MHz is too slow for
    // random small reads; 40 MHz holds on most cards.
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.do_transaction = card_transaction;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = SD_PIN_CLK;
    slot.cmd = SD_PIN_CMD;
    slot.d0 = SD_PIN_D0;
    slot.d1 = GPIO_NUM_NC;
    slot.d2 = GPIO_NUM_NC;
    slot.d3 = GPIO_NUM_NC;
    slot.cd = GPIO_NUM_NC;
    slot.wp = GPIO_NUM_NC;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    const esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = format_if_failed,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };

    esp_err_t err = esp_vfs_fat_sdmmc_mount(
        SD_MOUNT_POINT, &host, &slot, &mount_config, &card
    );
    // Retry marginal cards at standard speed; an automatic probe never formats.
    if (!format_if_failed && (err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_CRC ||
                              err == ESP_ERR_INVALID_RESPONSE || err == ESP_FAIL)) {
        card = NULL;
        vTaskDelay(pdMS_TO_TICKS(200));
        if (!read_pico_sd_media_lost() && read_pico_sd_present()) {
            host.max_freq_khz = SDMMC_FREQ_DEFAULT;
            err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot, &mount_config, &card);
        }
    }
    if (err != ESP_OK) {
        card = NULL;
        ESP_LOGW(TAG, "Mount failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void close_card(void) {
    if (card != NULL) {
        esp_err_t err = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, card);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "unmount %s", esp_err_to_name(err));
        }
        card = NULL;
    }
}

static void probe_task(void* arg) {
    (void)arg;
    read_pico_sd_info_t info = { 0 };
    esp_err_t detect = read_pico_sd_detect(&info.present);
    if (detect != ESP_OK || !info.present) {
        info.error = detect == ESP_OK ? ESP_ERR_NOT_FOUND : detect;
        publish_info(&info);
        ESP_LOGI(TAG, "SD_CD absent, skip mount");
        vTaskDelete(NULL);
        return;
    }

    esp_err_t err = mount_card(false);
    fill_info(&info, err);
    if (err == ESP_OK) {
        ESP_LOGI(
            TAG,
            "Mounted %s, capacity=%llu MB, free=%llu MB",
            info.name,
            (unsigned long long)(info.capacity_bytes / (1024 * 1024)),
            (unsigned long long)(info.free_bytes / (1024 * 1024))
        );
    }
    publish_info(&info);
    if (info.needs_format) {
        ESP_LOGW(TAG, "SD present but no FAT, ask user to format");
    }
    vTaskDelete(NULL);
}

esp_err_t read_pico_sd_start_probe(void) {
    bool present;
    esp_err_t detect = read_pico_sd_detect(&present);
    if (detect != ESP_OK) return detect;
    portENTER_CRITICAL(&state_lock);
    observe_media_locked(present);
    esp_err_t err = ESP_OK;
    if (probe_state == 1) err = ESP_ERR_NOT_FINISHED;
    else if (media_invalidated) err = cached_info.error;
    else if (probe_state == 2) err = cached_info.mounted ? ESP_OK :
        cached_info.error != ESP_OK ? cached_info.error : ESP_FAIL;
    else if (!present) {
        probe_state = 2;
        err = ESP_ERR_NOT_FOUND;
    } else {
        memset(&cached_info, 0, sizeof(cached_info));
        cached_info.present = true;
        cached_info.error = ESP_ERR_NOT_FINISHED;
        ++media_epoch;
        probe_state = 1;
    }
    bool start = err == ESP_OK && probe_state == 1;
    portEXIT_CRITICAL(&state_lock);
    if (!start) return err;
    BaseType_t created = xTaskCreate(
        probe_task, "sd_probe", 4096, NULL, 5, NULL
    );
    if (created != pdPASS) {
        portENTER_CRITICAL(&state_lock);
        probe_state = 0;
        cached_info.error = ESP_ERR_NO_MEM;
        portEXIT_CRITICAL(&state_lock);
        return ESP_ERR_NO_MEM;
    }
    return ESP_ERR_NOT_FINISHED;
}

esp_err_t read_pico_sd_get_info(read_pico_sd_info_t* info) {
    if (info == NULL) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&state_lock);
    unsigned epoch = media_epoch;
    bool debounce = cached_info.mounted || probe_state == 1;
    portEXIT_CRITICAL(&state_lock);
    bool present = false;
    esp_err_t detect = read_pico_sd_detect(&present);
    if (detect == ESP_OK && !present) {
        /* Card detect is an I2C read through the IO expander. One failed read
         * must not look like a removed card: re-probe before invalidating a
         * mounted card, which otherwise empties the shelf and jumps to HOME. */
        for (int attempt = 0; debounce && !present && detect == ESP_OK && attempt < 2; ++attempt) {
            vTaskDelay(pdMS_TO_TICKS(15));
            detect = read_pico_sd_detect(&present);
        }
    }
    portENTER_CRITICAL(&state_lock);
    if (epoch != media_epoch) {
        present = cached_info.present;
        detect = ESP_OK;
    } else if (detect == ESP_OK) observe_media_locked(present);
    else present = cached_info.present;
    *info = cached_info;
    esp_err_t err = detect != ESP_OK && !info->mounted && probe_state != 1 ? detect :
        !present || media_invalidated ? info->error :
        probe_state == 0 ? ESP_ERR_INVALID_STATE :
        probe_state == 1 ? ESP_ERR_NOT_FINISHED : info->error;
    portEXIT_CRITICAL(&state_lock);
    return err;
}

static void detect_task(void* arg) {
    (void)arg;
    for (;;) {
        portENTER_CRITICAL(&state_lock);
        bool watching = !media_invalidated && (cached_info.mounted || probe_state == 1);
        portEXIT_CRITICAL(&state_lock);
        if (watching) {
            read_pico_sd_info_t info;
            (void)read_pico_sd_get_info(&info);
        }
        vTaskDelay(pdMS_TO_TICKS(watching ? 50 : 200));
    }
}

esp_err_t read_pico_sd_start_monitor(void) {
    return xTaskCreate(detect_task, "sd_detect", 3072, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

bool read_pico_sd_check_retained(void) {
    // Called by the UI with network workers stopped, before reusing any handles.
    read_pico_sd_info_t info;
    if (read_pico_sd_get_info(&info) != ESP_OK || !info.mounted || !card) return false;
    if (sdmmc_get_status(card) == ESP_OK && !read_pico_sd_media_lost()) return true;
    portENTER_CRITICAL(&state_lock);
    media_invalidated = true;
    observe_media_locked(cached_info.present);
    portEXIT_CRITICAL(&state_lock);
    return false;
}

// 驱动操作期间占用忙状态，不在临界区执行 I/O。/ Reserve busy state across driver I/O outside the critical section.
static bool begin_operation(void) {
    portENTER_CRITICAL(&state_lock);
    bool ready = probe_state != 1;
    if (ready) { ++media_epoch; probe_state = 1; }
    portEXIT_CRITICAL(&state_lock);
    return ready;
}

esp_err_t read_pico_sd_remount(void) {
    if (!begin_operation()) return ESP_ERR_NOT_FINISHED;
    close_card();
    portENTER_CRITICAL(&state_lock);
    memset(&cached_info, 0, sizeof(cached_info));
    media_invalidated = false;
    ++media_epoch;
    probe_state = 0;
    portEXIT_CRITICAL(&state_lock);
    return read_pico_sd_start_probe();
}

esp_err_t read_pico_sd_sync(void) {
    if (!begin_operation()) return ESP_ERR_NOT_FINISHED;
    close_card();
    portENTER_CRITICAL(&state_lock);
    ++media_epoch;
    media_invalidated = false;
    cached_info = (read_pico_sd_info_t){ .error = ESP_ERR_INVALID_STATE };
    probe_state = 2;
    portEXIT_CRITICAL(&state_lock);
    return ESP_OK;
}

esp_err_t read_pico_sd_format(void) {
    read_pico_sd_info_t current;
    (void)read_pico_sd_get_info(&current);
    portENTER_CRITICAL(&state_lock);
    bool invalid = media_invalidated;
    bool busy = probe_state == 1;
    if (!invalid && !busy) { ++media_epoch; probe_state = 1; }
    portEXIT_CRITICAL(&state_lock);
    if (invalid) return current.present ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
    if (busy) return ESP_ERR_NOT_FINISHED;
    bool present;
    esp_err_t detect = read_pico_sd_detect(&present);
    if (detect != ESP_OK) {
        portENTER_CRITICAL(&state_lock);
        probe_state = 2;
        portEXIT_CRITICAL(&state_lock);
        return detect;
    }
    if (!present) {
        read_pico_sd_info_t info = { .error = ESP_ERR_NOT_FOUND };
        publish_info(&info);
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = ESP_OK;
    if (card == NULL) {
        err = mount_card(true);
    }
    // Mount-on-failure formatting alone does not erase an already valid FAT.
    // Explicit confirmation must always reach the actual format operation.
    if (err == ESP_OK) {
        err = esp_vfs_fat_sdcard_format(SD_MOUNT_POINT, card);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "format %s", esp_err_to_name(err));
        }
    }

    // IDF 6.1 may return ESP_OK after the format helper's remount failed and
    // released card. Verify VFS before fill_info dereferences the card pointer.
    // INVALID_STATE means the VFS was removed; its card pointer is no longer safe.
    if (card != NULL) {
        uint64_t total = 0, available = 0;
        esp_err_t verified = esp_vfs_fat_info(SD_MOUNT_POINT, &total, &available);
        if (verified == ESP_ERR_INVALID_STATE) card = NULL;
        if (err == ESP_OK && verified != ESP_OK) err = verified;
    }

    read_pico_sd_info_t info = { 0 };
    fill_info(&info, err);
    if (err == ESP_OK) {
        ensure_font_dirs();
        fill_info(&info, ESP_OK);
        ESP_LOGI(TAG, "formatted %s", info.name);
    }
    publish_info(&info);
    return err == ESP_OK ? info.error : err;
}
