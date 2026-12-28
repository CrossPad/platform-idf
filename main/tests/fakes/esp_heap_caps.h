// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#define MALLOC_CAP_DMA      (1u << 3)
#define MALLOC_CAP_SPIRAM   (1u << 10)
#define MALLOC_CAP_INTERNAL (1u << 11)
#define MALLOC_CAP_CACHE_ALIGNED (1u << 19)
void *heap_caps_malloc(size_t size, uint32_t caps);
void heap_caps_free(void *ptr);
