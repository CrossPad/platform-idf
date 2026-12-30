// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "esp_err.h"
#include "wear_levelling.h"
#include <cstddef>
typedef struct {
    bool format_if_mount_failed;
    int max_files;
    size_t allocation_unit_size;
} esp_vfs_fat_mount_config_t;
inline esp_err_t esp_vfs_fat_spiflash_mount_rw_wl(const char *, const char *,
                                                  const esp_vfs_fat_mount_config_t *, wl_handle_t *) { return ESP_FAIL; }
inline esp_err_t esp_vfs_fat_info(const char *, uint64_t *, uint64_t *) { return ESP_FAIL; }
