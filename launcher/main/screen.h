#pragma once

#include <stddef.h>
#include <stdint.h>

/** The pads and their LEDs, the panel with LVGL, touch, the encoder, the power
 *  button and the battery, for crosspad-gui's screens. After services_start()
 *  and bsp_display_reset_early(). False: there is no panel, and the pads and
 *  LEDs are left alone too. The panel is dark until screen_light(true). */
bool screen_start();

/** The panel and the pads as bright as the settings have them, or dark: a lit
 *  panel shows white while the ESP restarts. */
void screen_light(bool on);

/** The pads' LEDs off for a switch-off; may come before screen_start(). */
void screen_pads_dark();

/** Bytes the LVGL task's stack has never used. */
uint32_t screen_stack_free();
