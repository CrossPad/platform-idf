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
 * The device role is torn down for good: only a restart brings it back. The
 * board does not power the port itself; the STM has to pass 5 V through to it.
 */
esp_err_t usb_host_audio_start(void);
bool usb_host_audio_active(void);

#ifdef __cplusplus
}
#endif
