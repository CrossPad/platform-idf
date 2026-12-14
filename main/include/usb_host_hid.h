#pragma once

/**
 * @file usb_host_hid.h
 * @brief A mouse or keyboard on the ESP port, while the board hosts it.
 *
 * The STM powers any sink on the ESP port and the ESP takes the host role
 * (usb_host_audio.h); a mouse or keyboard there then works as one on the STM
 * port does. TinyUSB's HID host hands the reports over from the host task;
 * the MIDI task turns them into the STM's own mouse and key frames
 * (crosspad-core HidHostInput) and hands those to Stm32MessageHandler, so the
 * cursor, the wheel, typing and the pad block go through usb_mouse.cpp and
 * usb_keyboard.cpp unchanged. The right button and Escape are the power
 * button's bit: usb_host_hid_back_held().
 *
 * Mice are read in the report protocol with their report descriptor parsed
 * (a boot mouse whose descriptor gives no layout is put in the boot
 * protocol), keyboards in the boot protocol, as on the STM.
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Before the host stack starts: the queue, and the protocol mice are read in. */
void usb_host_hid_init(void);

/** After the host stack is down: a mouse or keyboard still attached goes. */
void usb_host_hid_deinit(void);

/** From the MIDI task, every pass: reports in, frames out, auto-repeat. */
void usb_host_hid_poll(void);

/** The right mouse button or Escape is down (held at least 100 ms), from any task. */
bool usb_host_hid_back_held(void);

#ifdef __cplusplus
}
#endif
