// SPDX-License-Identifier: GPL-3.0-or-later
// The test owns the clock: fake_fx_advance_us() moves it.
#pragma once
#include <cstdint>
int64_t esp_timer_get_time(void);
void fake_fx_advance_us(int64_t us);
