// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
uint32_t esp_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len);
