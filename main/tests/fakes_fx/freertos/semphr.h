// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "freertos/FreeRTOS.h"
#include <atomic>
typedef struct FakeSemaphore *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
extern std::atomic<int> fake_fx_extra_gives;   ///< gives of a semaphore that had them all
