// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
typedef int esp_err_t;
#define ESP_ERR_WIFI_BASE 0x3000
const char *esp_err_to_name(esp_err_t code);
