#pragma once

/*
 * A USB mouse on the STM port (PCB 2.1), for working the board without
 * touching the screen. The STM hosts the mouse and reads its reports (one on
 * the ESP port goes through usb_host_hid.cpp into the same frames); what
 * reaches here (crosspad-core CROSSPAD_CMD_MOUSE) is the cursor position, the
 * left and middle buttons and whether a mouse is attached -- its wheel already arrives as
 * encoder steps and its right button as the power button's bit.
 *
 *   - the cursor is shown while a mouse is attached and hidden when it goes
 *     (an explicit detach, or no frame for kStaleMs: the STM repeats one every
 *     second while attached);
 *   - the left button is a finger at the cursor (touch_trace_pointer): tap,
 *     long press and drag, swipes included;
 *   - the middle button is the encoder's switch, held as long as it is.
 *
 * It also shows the STM's notices about the device on that port
 * (CROSSPAD_CMD_USB_HOST_NOTICE): an audio device gets a toast that its sound
 * does not travel through this port.
 */

#include <stdbool.h>
#include <stdint.h>

/** Registers the callbacks with the STM message handler. */
void usb_mouse_init(void);

struct UsbMouseState {
    bool     attached;
    bool     left;
    bool     middle;
    uint16_t x, y;
    uint32_t frames;   /* CROSSPAD_CMD_MOUSE frames since boot */
};
UsbMouseState usb_mouse_state(void);
