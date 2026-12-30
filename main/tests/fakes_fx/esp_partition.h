// SPDX-License-Identifier: GPL-3.0-or-later
// The assets partition in memory. Without a test that gives it a size there is
// none, and ASSETS_* answers no_partition.
#pragma once
#include "esp_err.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>
typedef struct { uint32_t size; } esp_partition_t;
#define ESP_PARTITION_TYPE_DATA    1
#define ESP_PARTITION_SUBTYPE_ANY  0xff
extern std::vector<uint8_t> fake_fx_assets;
extern std::function<void()> fake_fx_on_erase;   ///< while the partition is being erased, on the worker
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label);
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t n);
esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t n);
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t n);
