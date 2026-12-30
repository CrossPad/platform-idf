// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-ins for the board calls main/file_transfer.cpp makes. Queues
// come from fakes/fake_idf.cpp; the transfer worker is a detached thread, as
// the forwarder task is there.
#include "CrosspadPlatform.hpp"
#include "esp_crc.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tusb_cdc_acm.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

struct FakeSemaphore {
    std::mutex m;
    std::condition_variable cv;
    UBaseType_t count;
    UBaseType_t max;
};

namespace {
std::atomic<int64_t> g_now_us{1000000};
std::mutex &txMutex() { static auto *m = new std::mutex; return *m; }
std::string &txText() { static auto *s = new std::string; return *s; }
} // namespace

int64_t esp_timer_get_time(void) { return g_now_us.load(); }
void fake_fx_advance_us(int64_t us) { g_now_us.fetch_add(us); }

uint32_t esp_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len) {
    crc = ~crc;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

std::function<void(const std::string &)> fake_fx_on_tx;

size_t tinyusb_cdcacm_write_queue(int, const uint8_t *data, size_t len) {
    const std::string piece(reinterpret_cast<const char *>(data), len);
    {
        std::lock_guard<std::mutex> lock(txMutex());
        txText() += piece;
    }
    if (fake_fx_on_tx) fake_fx_on_tx(piece);
    return len;
}

std::string fake_fx_take_tx(void) {
    std::lock_guard<std::mutex> lock(txMutex());
    std::string out;
    out.swap(txText());
    return out;
}

std::vector<uint8_t> fake_fx_assets;
std::function<void()> fake_fx_on_erase;

const esp_partition_t *esp_partition_find_first(int, int, const char *) {
    static esp_partition_t p;
    p.size = static_cast<uint32_t>(fake_fx_assets.size());
    return p.size ? &p : nullptr;
}

esp_err_t esp_partition_erase_range(const esp_partition_t *, size_t off, size_t n) {
    if (fake_fx_on_erase) fake_fx_on_erase();
    std::fill_n(fake_fx_assets.begin() + off, n, 0xFF);
    return ESP_OK;
}

esp_err_t esp_partition_write(const esp_partition_t *, size_t off, const void *src, size_t n) {
    std::copy_n(static_cast<const uint8_t *>(src), n, fake_fx_assets.begin() + off);
    return ESP_OK;
}

esp_err_t esp_partition_read(const esp_partition_t *, size_t off, void *dst, size_t n) {
    std::copy_n(fake_fx_assets.begin() + off, n, static_cast<uint8_t *>(dst));
    return ESP_OK;
}

std::atomic<int> fake_fx_extra_gives{0};

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial) {
    auto *s = new FakeSemaphore;
    s->count = initial;
    s->max = max;
    return s;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks) {
    std::unique_lock<std::mutex> lock(s->m);
    if (!s->cv.wait_for(lock, std::chrono::milliseconds(ticks), [s] { return s->count > 0; })) return pdFALSE;
    s->count--;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
    std::lock_guard<std::mutex> lock(s->m);
    if (s->count >= s->max) { ++fake_fx_extra_gives; return pdFALSE; }
    s->count++;
    s->cv.notify_all();
    return pdTRUE;
}

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *, uint32_t, void *arg,
                                   UBaseType_t, TaskHandle_t *handle, BaseType_t) {
    std::thread(fn, arg).detach();
    if (handle) *handle = reinterpret_cast<TaskHandle_t>(fn);
    return pdPASS;
}

// Weak: a definition in fakes/fake_idf.cpp takes over where there is one.
__attribute__((weak)) void vTaskDelay(TickType_t) {}

crosspad::PadAnimator &crosspad::getPadAnimator() {
    static auto *a = new PadAnimator;
    return *a;
}
