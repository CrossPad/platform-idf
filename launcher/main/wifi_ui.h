#pragma once

#include <stddef.h>

/** The Wi-Fi page: crosspad-gui's, over wifi_link. LVGL thread only. */
void wifi_ui_open();
/** Every 250 ms, page or not. */
void wifi_ui_tick();
/** Wi-Fi is allowed, and there is a network to join. */
bool wifi_ui_online();
/** The network it is connected to, "" for none. */
const char *wifi_ui_network();
