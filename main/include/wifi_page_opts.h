#pragma once

/**
 * @file wifi_page_opts.h
 * @brief The WiFi page (crosspad-net) as this firmware shows it, with its
 *        account, its ping and network mode behind the page's hooks.
 */

#ifdef USE_LVGL
#include "wifi_page.h"

/** Settings -> WiFi in a normal boot: the page holds a lease and may offer network mode. */
extern const wifi_page_opts_t kWifiPageSettings;
/** The WiFi tab of network mode: the screen holds the lease, and there is nowhere further to go. */
extern const wifi_page_opts_t kWifiPageNetMode;

#endif // USE_LVGL
