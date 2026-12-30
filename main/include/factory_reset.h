#pragma once

/*
 * The factory reset of Settings -> System: everything the device has saved
 * goes, then it restarts as on its first day.
 *
 * Erased: the whole `nvs` partition (settings, saved WiFi networks, the
 * crosspad.app link, the USB profile, what the slots ran) and the `coredump`
 * partition, whose dumps hold copies of RAM. By partition and not key by key,
 * because NVS only marks an erased entry and leaves its bytes in flash until
 * the page is reused. Kept: the SD card, both firmware slots, `assets`.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Any task, the LVGL one included: the erase runs on a one-shot task with an
 * internal stack and ends in esp_restart(). False = that task could not be
 * created, nothing was erased and nothing restarts. */
bool factory_reset_start(void);

#ifdef __cplusplus
}
#endif
