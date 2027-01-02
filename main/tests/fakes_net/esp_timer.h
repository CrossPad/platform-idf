/* esp_timer on a clock the test advances (fake_net::advance()). */
#pragma once
#include <cstdint>
#include "esp_err.h"
typedef void (*esp_timer_cb_t)(void*);
struct FakeTimer;
typedef FakeTimer* esp_timer_handle_t;
struct esp_timer_create_args_t {
    esp_timer_cb_t callback;
    void* arg;
    const char* name;
};
esp_err_t esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t* out);
esp_err_t esp_timer_delete(esp_timer_handle_t t);
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us);
esp_err_t esp_timer_stop(esp_timer_handle_t t);
