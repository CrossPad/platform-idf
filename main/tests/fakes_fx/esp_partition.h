// SPDX-License-Identifier: GPL-3.0-or-later
// No assets partition on the host: ASSETS_* answers no_partition.
#pragma once
#include "esp_err.h"
#include <cstddef>
typedef struct { uint32_t size; } esp_partition_t;
#define ESP_PARTITION_TYPE_DATA    1
#define ESP_PARTITION_SUBTYPE_ANY  0xff
inline const esp_partition_t *esp_partition_find_first(int, int, const char *) { return nullptr; }
inline esp_err_t esp_partition_erase_range(const esp_partition_t *, size_t, size_t) { return ESP_FAIL; }
inline esp_err_t esp_partition_write(const esp_partition_t *, size_t, const void *, size_t) { return ESP_FAIL; }
inline esp_err_t esp_partition_read(const esp_partition_t *, size_t, void *, size_t) { return ESP_FAIL; }
