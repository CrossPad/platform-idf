#pragma once
// LVGL refresh accounting: how long each refresh cycle takes and how much of
// it is spent rendering versus waiting for the panel to take the last flush.
// Read-and-clear over CDC (`LVGL_STATS`), so a bracketed window -- a scroll
// burst, an app start -- reports its own worst and average case.
#include <stddef.h>
#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

void lvgl_stats_install(lv_display_t* disp);
/// Refreshes since the start, for a rate over any stretch of time.
uint32_t lvgl_stats_frames(void);
/// Formats one `LVGLSTATS: ...` line into buf and clears the counters.
void lvgl_stats_report(char* buf, size_t len);
/// Emits one `LVGLINV: x1 y1 x2 y2` row per invalidated area since the last
/// dump (oldest first, at most the last 256), then `LVGLINV: end dropped=N`.
void lvgl_stats_inv_dump(void (*emit)(const char*));
/// Emits one `LVGLSLOW: ...` row per frame over 80 ms since the last dump (the
/// last 24), then `LVGLSLOW: end dropped=N now_ms=T`: how long it took, how
/// much of that was the LVGL task's own CPU time and how much layout, how many
/// pixels in how many areas, and whether LVGL had run out of room for areas
/// and redrew the whole screen (full=1).
void lvgl_stats_slow_dump(void (*emit)(const char*));
/// LVGL built-in profiler. mode 1 arms a fresh 64 kB trace now, mode 2 arms
/// it for the next frame that redraws more than a status-bar tick (one frame
/// fits the buffer, a whole encoder step does not), mode 0 stops it and emits
/// one `LVGLPROF: <systrace line>` row per event. Built only with
/// LV_USE_PROFILER; otherwise answers `LVGLPROF: err not_built`.
void lvgl_stats_prof(int mode, void (*emit)(const char*));

#ifdef __cplusplus
}
#endif
