#pragma once
#include <cstdint>
typedef struct FakeTimer* esp_timer_handle_t;
int64_t esp_timer_get_time(void);
