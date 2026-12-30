// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include "EspEventBus.hpp"
#include "freertos/queue.h"

#include <atomic>
#include <chrono>
#include <thread>

extern std::atomic<uint32_t> g_event_bus_full;
extern std::atomic<uint32_t> g_event_bus_wait_max_us;

// esp_event's loop as far as the bus sees it: a queue somebody empties.
esp_err_t esp_event_loop_create(const esp_event_loop_args_t *args, esp_event_loop_handle_t *loop) {
    *loop = xQueueCreate(static_cast<UBaseType_t>(args->queue_size), sizeof(int32_t));
    return ESP_OK;
}
esp_err_t esp_event_loop_delete(esp_event_loop_handle_t) { return ESP_OK; }
static QueueHandle_t s_queue;
esp_err_t esp_event_handler_register_with(esp_event_loop_handle_t loop, esp_event_base_t, int32_t,
                                          esp_event_handler_t, void *) {
    s_queue = static_cast<QueueHandle_t>(loop);
    return ESP_OK;
}
esp_err_t esp_event_post_to(esp_event_loop_handle_t loop, esp_event_base_t, int32_t id, const void *, size_t,
                            TickType_t ticks) {
    return xQueueSend(static_cast<QueueHandle_t>(loop), &id, ticks) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
esp_err_t esp_event_isr_post_to(esp_event_loop_handle_t, esp_event_base_t, int32_t, const void *, size_t,
                                BaseType_t *) {
    return ESP_OK;
}

TEST_CASE("event bus: a post that had to wait is counted, and lost it is not", "[event-bus]") {
    crosspad::EspEventBusConfig config;
    config.queueSize = 4;
    crosspad::EspEventBus bus(config);
    REQUIRE(bus.init());
    const auto post = [&] { return bus.postPadPressed(0, true, 90, crosspad::EventSource::PadManager); };
    for (int i = 0; i < 4; ++i) CHECK(post());
    CHECK(g_event_bus_full == 0);
    CHECK(g_event_bus_wait_max_us == 0);

    std::thread bus_task([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        int32_t id;
        xQueueReceive(s_queue, &id, 0);
    });
    CHECK(post());
    bus_task.join();
    CHECK(g_event_bus_full == 1);
    CHECK(g_event_bus_wait_max_us >= 10000);
    CHECK(uxQueueMessagesWaiting(s_queue) == 4);
    CHECK(crosspad::esp_event_bus_pending() == 5);
}
