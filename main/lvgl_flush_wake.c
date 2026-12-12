// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file lvgl_flush_wake.c
 * @brief LVGL's "band done" report wakes the BSP's flush wait.
 *
 * lv_display_flush_ready() runs from the SPI's interrupt when the panel has
 * taken a band. Wrapped (-Wl,--wrap in main/CMakeLists.txt), it also gives
 * the BSP's flush-wait semaphore, so LVGL sleeps until the band is done
 * instead of a whole tick past it.
 */
#include "lvgl.h"
#include "crosspad_s3.h"
#include "wrap_stats.h"

void __real_lv_display_flush_ready(lv_display_t *d);

void __wrap_lv_display_flush_ready(lv_display_t *d)
{
    WRAP_STATS_HIT(lv_display_flush_ready);
    __real_lv_display_flush_ready(d);
    bsp_display_flush_done();
}
