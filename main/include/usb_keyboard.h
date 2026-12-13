#pragma once

/*
 * A USB keyboard on the STM port (PCB 2.1), for typing on the board -- a WiFi
 * password, a kit's or a track's name -- and for working it without the
 * screen. The STM hosts the keyboard and translates its keys (US layout, AltGr
 * for the Polish letters); what reaches here is one crosspad-core
 * CROSSPAD_CMD_KEY per key typed, auto-repeats included, and Escape never:
 * it arrives as the power button's bit (click = back, hold = drawer).
 *
 * A key goes where the encoder's focus is:
 *   - in a text field (a focused lv_keyboard's text area, or a focused text
 *     area): characters are typed, Backspace/Delete erase, Left/Right/Home/End
 *     move the cursor, Enter is the on-screen keyboard's OK;
 *   - elsewhere, and Up/Down/Tab everywhere: the encoder -- Down, Right and Tab
 *     one step on, Up, Left and Shift+Tab one step back, Enter a press.
 *
 * Outside a text field the 4x4 block 1-4 / Q-R / A-F / Z-V plays the pads
 * (CROSSPAD_CMD_KEY_PAD, positional: Z is pad 0, 4 is pad 15), wired in
 * midiCallbacks.cpp next to the STM's digital pads.
 */

#include <stdint.h>

/** Registers the callback with the STM message handler. */
void usb_keyboard_init(void);

/** True while the encoder's focus is in a text field (sampled by an LVGL
 *  timer, so any task may ask). */
bool usb_keyboard_in_text(void);

/** CROSSPAD_CMD_KEY frames since boot, and the last code. */
uint32_t usb_keyboard_keys(void);
uint16_t usb_keyboard_last(void);
