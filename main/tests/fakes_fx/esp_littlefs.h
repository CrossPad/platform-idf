// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "esp_err.h"
#include <cstddef>
inline esp_err_t esp_vfs_littlefs_unregister(const char *) { return ESP_OK; }
inline esp_err_t esp_littlefs_info(const char *, size_t *, size_t *) { return ESP_FAIL; }
