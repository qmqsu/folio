#pragma once
#include "esp_err.h"
#define ESP_EXT1_WAKEUP_ANY_HIGH 1
#define esp_sleep_enable_gpio_wakeup() ESP_ERR_NOT_SUPPORTED
#define esp_sleep_enable_ext1_wakeup_io(mask, mode) ((void)(mask), (void)(mode), ESP_ERR_NOT_SUPPORTED)
