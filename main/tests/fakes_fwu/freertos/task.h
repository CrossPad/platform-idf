#pragma once
#include "freertos/FreeRTOS.h"
typedef void (*TaskFunction_t)(void*);
typedef void* TaskHandle_t;
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char* name, uint32_t stack, void* arg,
                                           UBaseType_t prio, TaskHandle_t* out, BaseType_t core, uint32_t caps);
inline void vTaskDeleteWithCaps(TaskHandle_t) {}   // every task of the updater ends with it
inline void vTaskDelay(TickType_t) {}
inline UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 1024; }
