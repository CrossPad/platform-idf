// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "esp_err.h"
#include "wear_levelling.h"
#include <cstddef>
#include <cstdio>   // before the define: it undoes one
/** file_transfer.cpp's rename(), in the test's hands: FatFs refuses a name that
 *  is taken, the host does not. */
extern "C" int fake_fx_rename(const char *from, const char *to) noexcept;
#define rename fake_fx_rename
typedef struct {
    bool format_if_mount_failed;
    int max_files;
    size_t allocation_unit_size;
} esp_vfs_fat_mount_config_t;
inline esp_err_t esp_vfs_fat_spiflash_mount_rw_wl(const char *, const char *,
                                                  const esp_vfs_fat_mount_config_t *, wl_handle_t *) { return ESP_FAIL; }
inline esp_err_t esp_vfs_fat_info(const char *, uint64_t *, uint64_t *) { return ESP_FAIL; }
