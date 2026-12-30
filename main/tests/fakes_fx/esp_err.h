// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-ins for what main/file_transfer.cpp includes (test_file_transfer.cpp).
#pragma once
#include <cstdint>
typedef int esp_err_t;
#define ESP_OK   0
#define ESP_FAIL (-1)
inline const char *esp_err_to_name(esp_err_t) { return "ESP_FAIL"; }
