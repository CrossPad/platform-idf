// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdlib>
#define MALLOC_CAP_SPIRAM   (1u << 10)
#define MALLOC_CAP_INTERNAL (1u << 11)
inline void *heap_caps_malloc(size_t n, unsigned) { return std::malloc(n); }
inline size_t heap_caps_get_largest_free_block(unsigned) { return 1u << 20; }
