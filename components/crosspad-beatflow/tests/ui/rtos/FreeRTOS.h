// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/* The few FreeRTOS calls Beat Flow makes, over std::thread: enough to run the
 * app and its worker on a host. Nothing here is ever freed. */
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
using BaseType_t = int;
using TickType_t = uint32_t;
using StackType_t = uint8_t;
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 0xFFFFFFFFu
#define pdMS_TO_TICKS(ms) (ms)
struct RtosTask { std::mutex m; std::condition_variable cv; uint32_t n = 0; };
using TaskHandle_t = RtosTask*;
using SemaphoreHandle_t = std::mutex*;
inline thread_local TaskHandle_t t_rtosSelf = nullptr;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::mutex(); }
inline int xSemaphoreTake(SemaphoreHandle_t s, TickType_t) { s->lock(); return pdTRUE; }
inline int xSemaphoreGive(SemaphoreHandle_t s) { s->unlock(); return pdTRUE; }
inline void vTaskDelay(TickType_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline BaseType_t xTaskCreate(void (*fn)(void*), const char*, uint32_t, void* arg, int, TaskHandle_t* out) {
    auto* t = new RtosTask();
    *out = t;
    std::thread([=] { t_rtosSelf = t; fn(arg); }).detach();
    return pdPASS;
}
inline void xTaskNotifyGive(TaskHandle_t t) { { std::lock_guard<std::mutex> l(t->m); ++t->n; } t->cv.notify_one(); }
inline uint32_t ulTaskNotifyTake(int, TickType_t) {
    std::unique_lock<std::mutex> l(t_rtosSelf->m);
    t_rtosSelf->cv.wait(l, [] { return t_rtosSelf->n > 0; });
    const uint32_t n = t_rtosSelf->n;
    t_rtosSelf->n = 0;
    return n;
}
