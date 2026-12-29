// SPDX-License-Identifier: GPL-3.0-or-later
// The card itself is in the test that uses it (test_msc_card_io.cpp).
#pragma once
#include <cstddef>
#include "esp_err.h"
#include "sd_protocol_types.h"
esp_err_t sdmmc_write_sectors(sdmmc_card_t *card, const void *src, size_t start, size_t count);
esp_err_t sdmmc_read_sectors(sdmmc_card_t *card, void *dst, size_t start, size_t count);
