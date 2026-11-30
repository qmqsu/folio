#pragma once
#include <stdbool.h>
#include "epdiy.h"
#include "esp_err.h"
typedef struct { bool touched; unsigned count; int x, y; } cst836u_touch_t;
typedef struct { int16_t x_mg,y_mg,z_mg; uint8_t status; } sc7a20h_sample_t;
typedef struct { int odr,fs; } sc7a20h_sensor_config_t;
#define SC7A20H_CONFIG_IDLE {0}
enum { SC7A20H_ODR_50=4, SC7A20H_FS_4G=1 };
typedef struct { EpdiyHighlevelState hl; uint8_t* framebuffer; void* touch; bool touch_ready, pmu_ready, sensor_ready; void* sensor; } read_pico_handle_t;
bool sc7a20h_powered(void* sensor);
esp_err_t sc7a20h_power_down(void* sensor);
esp_err_t sc7a20h_apply_config(void* sensor,const sc7a20h_sensor_config_t* config);
esp_err_t read_pico_accel_read(void* sensor,sc7a20h_sample_t* sample);
esp_err_t read_pico_init(read_pico_handle_t* hardware);
esp_err_t cst836u_read(void* touch, cst836u_touch_t* sample);
