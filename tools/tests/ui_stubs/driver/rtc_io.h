#pragma once
#include "esp_err.h"
#define rtc_gpio_is_valid_gpio(pin) ((void)(pin), 0)
#define rtc_gpio_pulldown_en(pin) ((void)(pin), ESP_ERR_NOT_SUPPORTED)
#define rtc_gpio_pullup_dis(pin) ((void)(pin), ESP_ERR_NOT_SUPPORTED)
