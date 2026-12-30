// SPDX-License-Identifier: GPL-3.0-or-later
// The vendored TinyUSB's MIDI device class built for the host tests.
#pragma once
#define CFG_TUSB_MCU             OPT_MCU_NONE
#define CFG_TUSB_OS              OPT_OS_NONE
#define CFG_TUSB_DEBUG           0
#define CFG_TUSB_RHPORT0_MODE    (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#define CFG_TUD_ENABLED          1
#define TUP_DCD_ENDPOINT_MAX     7
#define CFG_TUD_MIDI             1
#define CFG_TUD_MIDI_EP_BUFSIZE  64
#define CFG_TUD_MIDI_RX_BUFSIZE  64
#define CFG_TUD_MIDI_TX_BUFSIZE  64
