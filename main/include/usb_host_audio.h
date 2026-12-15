#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The ESP port as a USB host for an audio interface, the way a computer hosts
 * one: any UAC1 or UAC2 device (another CrossPad in its audio profile, a USB-C
 * headset) is configured for 16-bit PCM at the engine rate, mono or stereo.
 * What the device captures enters the mixer as its "USB" channel; what the
 * device plays is the mixer's USB bus -- the same two rings the device role
 * uses (usb_audio_port.h), so the RT task stays the only I2S reader and writer.
 *
 * The device role is torn down while the host role runs and reinstalled, in
 * the profile it had, by usb_host_audio_stop(). The ESP does not power the
 * port itself: on PCB r21 the STM passes 5 V from its own port through to a
 * sink it finds on the ESP port and asks for the host role
 * (CROSSPAD_USB_HOST_NOTICE_ESP_ON), and for the device role back once the
 * sink has gone (_ESP_OFF). A phone or a computer there is a source and stays
 * the host.
 *
 * @p loopback_test sends a numbered pattern instead of the mixer's bus and
 * checks what the device sends back, frame by frame (the other board's
 * capture source set to loopback, AUDIO_MIC_SRC 4): matched, corrupt and
 * zero frames, frames lost or repeated, and the round trip, on the console.
 * Nothing of it reaches the mixer.
 */
esp_err_t usb_host_audio_start(bool loopback_test);
/** The host role down and the device stack back. From the task that started it. */
esp_err_t usb_host_audio_stop(void);
bool usb_host_audio_active(void);

/** From any task: host (true) or be a device again (false); usb_host_audio_poll() does it. */
void usb_host_audio_request(bool host);
/** From the MIDI task, every pass: carries out the last request. */
void usb_host_audio_poll(void);
/** Once at boot, after the STM link is up: a sink the STM already powers on the ESP port is hosted. */
void usb_host_audio_sync(void);

#ifdef __cplusplus
}
#endif
