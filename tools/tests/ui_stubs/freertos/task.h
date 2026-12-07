#pragma once
#include <stddef.h>
#define pdPASS 1
int xTaskCreate(void (*work)(void*), const char* name, unsigned stack, void* arg,
                unsigned priority, void* handle);
static inline void vTaskDelete(void* task) { (void)task; }
static inline void* xTaskGetCurrentTaskHandle(void) {return (void*)1;}
#ifdef FOLIO_UI_TEST_SCHEDULER
void vTaskDelay(unsigned ticks);
#else
static inline void vTaskDelay(unsigned ticks) { (void)ticks; }
#endif
