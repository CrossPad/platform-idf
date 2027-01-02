#pragma once

#include <stdint.h>

#include "power_gate.h"

/** The console's input, the STM link with its heartbeat, then the wake gate. */
PowerGateWake board_start(const PowerGateHooks &hooks);

/** Asks the STM for a soft-off. */
bool board_send_power_off();

/** The STM is about to cut the rail. */
bool board_power_off_pending();

/** What a hand does to the board, as boot_handover::Countdown wants it. */
struct Inputs {
    uint32_t held = 0;     ///< bits 0-15 the pads, 16 the encoder's button
    uint8_t  detent = 0;   ///< changes when the encoder turns
    void read();
};

/** A line typed on the console, null when there is none. To the STM's idle timer a line is a touch. */
const char *board_console_line();
