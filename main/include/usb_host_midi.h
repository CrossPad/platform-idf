#pragma once

/**
 * @file usb_host_midi.h
 * @brief MIDI to and from the device the ESP port hosts.
 *
 * The board's USB MIDI (the `USB_MIDI` interface in midiCallbacks.cpp, its
 * handlers and every sender) stays what it is; in the host role its transport
 * goes through the hosted device's MIDI interface instead of TinyUSB's device
 * class. TinyUSB's host is driven from the host task alone, so the MIDI task
 * and the host task meet in two queues: usb_host_midi_pump() moves packets
 * between them and the device.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Before the host stack starts: the queues, and the transport switched over. */
void usb_host_midi_init(void);

/** After the host stack is down: the transport back on the device class, still
 *  blocked until the device stack is up again (usb_config_manager_reclaim_port). */
void usb_host_midi_deinit(void);

/** From the host task, every pass: received packets in, queued messages out. */
void usb_host_midi_pump(void);

/** Totals since boot, from any task: packets from the device, messages sent to
 *  it, and messages dropped because the queue to the host task was full. */
void usb_host_midi_counts(uint32_t *in, uint32_t *out, uint32_t *dropped);

#ifdef __cplusplus
}
#endif
