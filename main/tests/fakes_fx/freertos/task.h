// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../../fakes/freertos/task.h"
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                   UBaseType_t prio, TaskHandle_t *handle, BaseType_t core);
inline void vTaskDelay(TickType_t) {}
