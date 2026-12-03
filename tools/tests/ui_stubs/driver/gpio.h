#pragma once
#include "../../power_stubs/driver/gpio.h"

typedef int gpio_num_t;
enum { GPIO_NUM_NC = -1, GPIO_INTR_POSEDGE = 2, GPIO_INTR_HIGH_LEVEL = 3,
       GPIO_PULLUP_DISABLE = 0, GPIO_PULLDOWN_ENABLE = 1 };
#define GPIO_IS_VALID_GPIO(pin) ((pin) >= 0 && (pin) < 49)

// The UI fixture uses polled I2C with no interrupt pin.
#define gpio_config(io) ((void)(io), ESP_ERR_NOT_SUPPORTED)
#define gpio_wakeup_enable(pin, level) ((void)(pin), (void)(level), ESP_ERR_NOT_SUPPORTED)
#define gpio_set_intr_type(pin, type) ((void)(pin), (void)(type))
#define gpio_isr_handler_remove(pin) ((void)(pin))
#define gpio_install_isr_service(flags) ((void)(flags), ESP_ERR_NOT_SUPPORTED)
#define gpio_isr_handler_add(pin, fn, arg) ((void)(pin), (void)(fn), (void)(arg), ESP_ERR_NOT_SUPPORTED)
#define gpio_get_level(pin) ((void)(pin), 0)
