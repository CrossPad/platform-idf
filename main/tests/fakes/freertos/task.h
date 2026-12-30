// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "freertos/FreeRTOS.h"
#include <functional>

typedef void (*TaskFunction_t)(void *);
typedef void *TaskHandle_t;
TickType_t xTaskGetTickCount(void);
void vTaskDelay(TickType_t ticks);
extern thread_local int fake_delays;   ///< how often the calling thread has slept in vTaskDelay()
extern thread_local std::function<void()> fake_on_delay;   ///< called by its vTaskDelay(), before the sleep
