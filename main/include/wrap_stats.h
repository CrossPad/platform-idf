// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file wrap_stats.h
 * @brief How often each linker wrap has been entered since boot (WRAP_STATS).
 *
 * The firmware replaces twelve functions of IDF, TinyUSB and LVGL at link time
 * (-Wl,--wrap in main/CMakeLists.txt). A wrap reaches only the callers the
 * linker sees: when an update of one of those libraries renames the function,
 * inlines it or moves its caller to another entry point, the build still
 * links, the replacement is simply never called, and the board goes back to
 * the behaviour the wrap was there to remove. Each wrap therefore counts its
 * own calls, and crosspad-hil's smoke reads the counts after a boot: a zero
 * is a wrap that is no longer in the path.
 *
 * WRAP_STATS_LIST is the list of wraps: one entry per --wrap= in
 * main/CMakeLists.txt (main/tests/ compares the two), in the order
 * WRAP_STATS prints them.
 */

#include <stdint.h>

#define WRAP_STATS_LIST(X)   \
    X(dcd_event_handler)     \
    X(f_close)               \
    X(f_open)                \
    X(f_rename)              \
    X(f_unlink)              \
    X(lv_malloc_core)        \
    X(lv_realloc_core)       \
    X(lv_free_core)          \
    X(lv_display_flush_ready) \
    X(sdmmc_card_init)       \
    X(sdmmc_read_sectors)    \
    X(sdmmc_write_sectors)

#define WRAP_STATS_ID(name) WRAP_##name,
typedef enum {
    WRAP_STATS_LIST(WRAP_STATS_ID)
    WRAP_STATS_COUNT
} wrap_stats_id_t;
#undef WRAP_STATS_ID

#ifdef __cplusplus
extern "C" {
#endif

/** Calls since boot, by wrap. Plain increments from whatever task or
 *  interrupt the wrap runs in: two at once can lose one, which no reader
 *  minds -- what is read is whether a wrap ran at all. */
extern uint32_t g_wrap_calls[WRAP_STATS_COUNT];

#ifdef __cplusplus
}
#endif

/** First statement of `__wrap_<name>()`. A macro, not a function: the USB
 *  wrap is in IRAM and must not call into flash. */
#define WRAP_STATS_HIT(name) (g_wrap_calls[WRAP_##name]++)
