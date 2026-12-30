// SPDX-License-Identifier: GPL-3.0-or-later
// The FreeRTOS subset the overlays start their workers with. A task made here
// runs when the test says so (overlay_fakes.h).
#pragma once
#include <cstdint>
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                   UBaseType_t prio, TaskHandle_t *handle, BaseType_t core);
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           UBaseType_t prio, TaskHandle_t *handle, BaseType_t core, uint32_t caps);
inline void vTaskDelete(TaskHandle_t) {}
inline void vTaskDeleteWithCaps(TaskHandle_t) {}
inline void vTaskDelay(uint32_t) {}
