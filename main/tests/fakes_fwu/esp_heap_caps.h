#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#define MALLOC_CAP_INTERNAL 1u
#define MALLOC_CAP_SPIRAM   4u
#define MALLOC_CAP_8BIT     8u
inline void* heap_caps_calloc(size_t n, size_t s, uint32_t) { return std::calloc(n, s); }
inline void heap_caps_free(void* p) { std::free(p); }
