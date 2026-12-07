/* Include production BSP with driver calls mocked: never mounts real media. */
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_vfs_fat.h"
#include "freertos/task.h"
#include "read_pico_board.h"

static bool mock_present = true, mock_remount_failure;
static int mounts, formats, directories;
static esp_err_t mount_status, format_status, info_status;
static esp_err_t detect_status;
static bool standard_speed_only;
static bool swap_during_mount, bounce_back;
static int transactions, unmounts;
static esp_err_t transaction_status, command_status, retained_status;
static void (*monitor)(void*);
static jmp_buf monitor_yield;
static sdmmc_card_t* live_card;
static size_t copy_string(char* to, const char* from, size_t cap) {
    size_t size = strlen(from); if (cap) { size_t n = size < cap - 1 ? size : cap - 1; memcpy(to, from, n); to[n] = 0; } return size;
}
static int fake_mkdir(const char* path, mode_t mode) {
    (void)mode; assert(!strncmp(path, "/sdcard/", 8)); ++directories; return 0;
}
#define mkdir fake_mkdir
#define strlcpy copy_string
#include "../../components/read_pico/read_pico_sd.c"
#undef mkdir
#undef strlcpy

bool read_pico_sd_present(void) { return mock_present; }
esp_err_t read_pico_sd_detect(bool* present) {
    if (detect_status == ESP_OK) *present = mock_present;
    return detect_status;
}
const char* esp_err_to_name(esp_err_t status) { (void)status; return "mock"; }
BaseType_t xTaskCreate(void (*task)(void*), const char* name, unsigned stack, void* arg, unsigned priority, void* handle) {
    (void)stack; (void)priority; (void)handle;
    if (!strcmp(name,"sd_detect")) monitor=task;
    else task(arg);
    return pdPASS;
}
void vTaskDelay(unsigned ticks) {
    if(bounce_back && ticks==15){mock_present=true;bounce_back=false;}
    if(monitor && ticks==50)longjmp(monitor_yield,1);
}
esp_err_t sdmmc_host_do_transaction(int slot, sdmmc_command_t* cmd) {
    (void)slot; ++transactions; cmd->error=command_status; return transaction_status;
}
esp_err_t sdmmc_get_status(sdmmc_card_t* current) { assert(current==live_card); return retained_status; }
void vTaskDelete(void* task) { (void)task; }
static sdmmc_card_t* new_card(void) {
    sdmmc_card_t* value = calloc(1, sizeof(*value)); assert(value);
    strcpy(value->cid.name, "TEST"); value->csd.capacity = 1000; value->csd.sector_size = 512; return value;
}
esp_err_t esp_vfs_fat_sdmmc_mount(const char* path, const sdmmc_host_t* host,
                                 const sdmmc_slot_config_t* slot, const esp_vfs_fat_sdmmc_mount_config_t* config, sdmmc_card_t** output) {
    assert(!strcmp(path, "/sdcard") && host->max_freq_khz && slot->width == 1 && config->max_files == 8);
    ++mounts;
    assert(host->do_transaction==card_transaction);
    if(swap_during_mount) {
        swap_during_mount=false;mock_present=false;
        read_pico_sd_info_t info;
        assert(read_pico_sd_get_info(&info)==ESP_ERR_NOT_FOUND);
        mock_present=true;
        assert(read_pico_sd_remount()==ESP_ERR_NOT_FINISHED && !unmounts);
    }
    if (standard_speed_only) {
        assert(!config->format_if_mount_failed);
        if (host->max_freq_khz > SDMMC_FREQ_DEFAULT) return ESP_ERR_INVALID_CRC;
    }
    if (mount_status == ESP_OK) *output = live_card = new_card();
    return mount_status;
}
esp_err_t esp_vfs_fat_sdcard_unmount(const char* path, sdmmc_card_t* value) {
    (void)path; assert(value == live_card); ++unmounts; free(value); live_card = NULL; return ESP_OK;
}
esp_err_t esp_vfs_fat_sdcard_format(const char* path, sdmmc_card_t* value) {
    assert(!strcmp(path, "/sdcard") && value == live_card && value); ++formats;
    if (mock_remount_failure) { free(live_card); live_card = NULL; info_status = ESP_ERR_INVALID_STATE; }
    return format_status;
}
esp_err_t esp_vfs_fat_info(const char* path, uint64_t* total, uint64_t* available) {
    assert(!strcmp(path, "/sdcard"));
    if (info_status == ESP_OK) { assert(live_card); *total = 500000; *available = 490000; }
    return info_status;
}
static void reset(bool mounted) {
    free(live_card); live_card = NULL; card = NULL;
    mock_present = true; mock_remount_failure = false; mounts = formats = directories = 0;
    mount_status = format_status = info_status = ESP_OK;
    detect_status = ESP_OK; standard_speed_only = false;
    command_status=transaction_status=retained_status=ESP_OK;
    swap_during_mount=bounce_back=false;
    transactions=unmounts=0;monitor=NULL;
    probe_state = 2; media_invalidated = false;
    memset(&cached_info, 0, sizeof(cached_info)); cached_info.present = true;
    if (mounted) { live_card = card = new_card(); cached_info.mounted = true; }
}
int main(void) {
    read_pico_sd_info_t snapshot;
    reset(true);
    assert(read_pico_sd_start_monitor()==ESP_OK && monitor);
    sdmmc_command_t cmd={0};
    for(unsigned i=0;i<32;++i) {
        mock_present=false;
        if(!setjmp(monitor_yield))monitor(NULL);
        mock_present=true;
        assert(read_pico_sd_media_lost() && card_transaction(1,&cmd)==ESP_ERR_NOT_FOUND);
        assert(transactions==(int)i && unmounts==(int)i);
        assert(read_pico_sd_get_info(&snapshot)!=ESP_OK && snapshot.present && !snapshot.mounted);
        assert(read_pico_sd_sync()==ESP_OK && read_pico_sd_remount()==ESP_ERR_NOT_FINISHED);
        assert(!read_pico_sd_media_lost() && card_transaction(1,&cmd)==ESP_OK && !formats);
    }
    reset(true);command_status=ESP_ERR_TIMEOUT;
    assert(card_transaction(1,&cmd)==ESP_ERR_NOT_FOUND && read_pico_sd_media_lost());
    assert(card_transaction(1,&cmd)==ESP_ERR_NOT_FOUND && transactions==1);
    reset(true);assert(read_pico_sd_check_retained());
    retained_status=ESP_ERR_INVALID_RESPONSE;
    assert(!read_pico_sd_check_retained() && read_pico_sd_media_lost() && !unmounts);
    puts("Hotplug: 32 monitor-only pull/reinsert cycles reject stale I/O before unmount; command timeout and wake loss latched");
    reset(true);mock_present=false;bounce_back=true;
    assert(read_pico_sd_get_info(&snapshot)==ESP_OK && snapshot.mounted && !read_pico_sd_media_lost());
    reset(false);probe_state=0;swap_during_mount=true;
    assert(read_pico_sd_start_probe()==ESP_ERR_NOT_FINISHED && mounts==1);
    assert(read_pico_sd_get_info(&snapshot)==ESP_ERR_INVALID_STATE && snapshot.present && !snapshot.mounted);
    assert(read_pico_sd_remount()==ESP_ERR_NOT_FINISHED && mounts==2 && unmounts==1);
    assert(read_pico_sd_get_info(&snapshot)==ESP_OK && snapshot.mounted && !formats);
    puts("Hotplug: contact bounce preserves mount; result of a probe spanning card replacement is rejected");
    reset(true); detect_status = ESP_ERR_TIMEOUT;
    assert(read_pico_sd_get_info(&snapshot) == ESP_OK && snapshot.mounted && !media_invalidated);
    assert(read_pico_sd_format() == ESP_ERR_TIMEOUT && !formats && cached_info.mounted);
    detect_status = ESP_OK; mock_present = false;
    assert(read_pico_sd_get_info(&snapshot) == ESP_ERR_NOT_FOUND && !snapshot.mounted);
    mock_present = true; standard_speed_only = true;
    assert(read_pico_sd_remount() == ESP_ERR_NOT_FINISHED);
    assert(read_pico_sd_get_info(&snapshot) == ESP_OK && snapshot.mounted && mounts == 2 && formats == 0);
    const esp_err_t errors[] = {ESP_FAIL, ESP_ERR_NO_MEM, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE};
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        reset(false);
        mount_status = errors[i];
        probe_task(NULL);
        assert(read_pico_sd_get_info(&snapshot) == mount_status);
        assert(snapshot.present && !snapshot.mounted && snapshot.needs_format == (mount_status == ESP_FAIL));
        assert(formats == 0);
    }
    reset(true); assert(read_pico_sd_format() == ESP_OK);
    assert(formats == 1 && mounts == 0 && directories == 3 && cached_info.mounted);
    reset(false); assert(read_pico_sd_format() == ESP_OK);
    assert(formats == 1 && mounts == 1 && directories == 3 && cached_info.mounted);
    reset(false); mount_status = ESP_FAIL;
    assert(read_pico_sd_format() == ESP_FAIL && formats == 0 && directories == 0 && !cached_info.mounted);
    reset(true); format_status = ESP_FAIL;
    assert(read_pico_sd_format() == ESP_FAIL && formats == 1 && !cached_info.mounted);
    reset(true); mock_remount_failure = true;
    assert(read_pico_sd_format() == ESP_ERR_INVALID_STATE && !card && !cached_info.mounted && directories == 0);
    reset(true); probe_state = 1;
    assert(read_pico_sd_format() == ESP_ERR_NOT_FINISHED && !formats);
    reset(true); media_invalidated = true;
    assert(read_pico_sd_format() == ESP_ERR_INVALID_STATE && !formats);
    reset(false); mock_present = false;
    assert(read_pico_sd_format() == ESP_ERR_NOT_FOUND && !formats && !mounts);
    reset(true); info_status = ESP_FAIL;
    assert(read_pico_sd_format() == ESP_FAIL && !cached_info.mounted && directories == 0);
    reset(false);
    puts("SD detect, hot swap, speed fallback and confirmed format driver states passed");
    return 0;
}
