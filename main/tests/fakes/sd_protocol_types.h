// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the part of ESP-IDF's card description main/msc_card_io.cpp reads.
#pragma once
typedef struct { int capacity; int sector_size; } sdmmc_csd_t;
typedef struct { sdmmc_csd_t csd; } sdmmc_card_t;
