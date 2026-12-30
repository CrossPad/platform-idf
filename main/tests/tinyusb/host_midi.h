// SPDX-License-Identifier: GPL-3.0-or-later
// The host's MIDI class, which tusb.h leaves out of this device-only build.
#pragma once
#include "tusb.h"
#undef tuh_int_handler   // tusb.h stubs it here
#include "host/usbh.h"
#include "class/midi/midi_host.h"
