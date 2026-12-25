#pragma once

#include <stddef.h>
#include <stdint.h>

#include "power_gate.h"

/** What a start does wrong on purpose: `fail <who> <how> <times>` on the
 *  launcher's console, kept in NVS (namespace "stub"). */
enum class Fail : uint8_t { None, Crash, Hang, HangLate };

/** The images that can fail, by the NVS key that counts for them. */
constexpr const char *kFailInstalled = "launcher";   ///< the installed launcher
constexpr const char *kFailTrial     = "trial";      ///< a launcher in a slot
constexpr const char *kFailSlot      = "slot";       ///< the slot stub

bool stub_fail_set(const char *who, Fail how, uint8_t times);
/** The failure of this start, one of its times used up. */
Fail stub_fail_take(const char *who);
/** Carries out `now` if it is `f`: a crash, or silence for good. */
void stub_fail_at(Fail f, Fail now);

/** The STM link with its heartbeat, then the wake gate. */
PowerGateWake stub_hardware(const PowerGateHooks &hooks);

/** Asks the STM for a soft-off. */
bool stub_send_power_off();

/** The STM is about to cut the rail. */
bool stub_power_off_pending();

/** A line typed on the console, null when there is none. */
const char *stub_console_line();

/** "PREFIX: boot version=... reset=..." : what the bench looks for. */
void stub_boot_marker(const char *prefix);
