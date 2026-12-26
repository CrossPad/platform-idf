#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#define MALLOC_CAP_INTERNAL 1u
#define MALLOC_CAP_DEFAULT  2u
#define MALLOC_CAP_SPIRAM   4u
inline size_t heap_caps_get_free_size(uint32_t) { return 4u * 1024 * 1024; }
inline size_t heap_caps_get_minimum_free_size(uint32_t) { return 4u * 1024 * 1024; }
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 1024u * 1024; }
inline void heap_caps_monitor_local_minimum_free_size_start() {}
inline void heap_caps_monitor_local_minimum_free_size_stop() {}
inline void* heap_caps_calloc(size_t n, size_t s, uint32_t) { return std::calloc(n, s); }
inline void heap_caps_free(void* p) { std::free(p); }
