/* A mutex that fails the test instead of deadlocking. */
#pragma once
#include <cstdio>
#include <cstdlib>
#include "freertos/FreeRTOS.h"
struct FakeMutex { bool held = false; };
typedef FakeMutex* SemaphoreHandle_t;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { static FakeMutex m; return &m; }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t wait) {
    if (m->held) {
        if (!wait) return pdFALSE;
        std::fputs("deadlock: the updater's lock taken twice\n", stderr);
        std::abort();
    }
    m->held = true;
    return pdTRUE;
}
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t m) {
    m->held = false;
    return pdTRUE;
}
