// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "freertos/FreeRTOS.h"
#include <atomic>
#include <mutex>

typedef std::timed_mutex *SemaphoreHandle_t;
typedef struct { int unused; } StaticSemaphore_t;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf);
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t m);
extern std::atomic<int> fake_blocked;   ///< threads waiting in xSemaphoreTake()
