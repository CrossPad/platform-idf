// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
struct esp_ip4_addr_t { uint32_t addr; };
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(a) (a)->addr & 255u, ((a)->addr >> 8) & 255u, ((a)->addr >> 16) & 255u, (a)->addr >> 24
