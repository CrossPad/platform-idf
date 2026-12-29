// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_RETURN_VOID_ON_ERROR(x, tag, ...) do { if ((x) != ESP_OK) return; } while (0)
