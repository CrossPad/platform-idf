/**
 * @file power_gate.h
 * @brief The wake gate and the soft-off, shared by every firmware that can be
 *        the first one to run after power-up.
 *
 * The STM32 powers the ESP on the first edge of the power button; the gate
 * holds the boot until the hold is long enough to be meant. A soft-off writes
 * a marker to NVS and restarts: on USB the rail may stay up, and the marker is
 * what keeps the next boot dark (deep sleep) until the STM says it woke.
 *
 * No crosspad-core in here: what the firmware does with its pads, its settings
 * and its boot record goes through PowerGateHooks. Needs bsp_stm32_init()
 * (UART + I2C) and NVS.
 */
#pragma once

#include <stdint.h>

/** Every hook but sendPowerOff may be null. */
struct PowerGateHooks {
    /** Writes waiting in RAM go to flash, before the marker (bounded: the STM
     *  cuts the rail ~500 ms after it asked). */
    void (*flushSettings)();
    /** The marker is written, the power-off is certain. On an internal stack:
     *  flash writes are allowed. */
    void (*afterMarker)();
    /** Deep sleep starts in a moment. */
    void (*beforeSleep)();
    /** Animations end and the strip goes black. */
    void (*padsDark)();
    /** Animations end and the strip's brightness goes to 0. */
    void (*padsDim)();
    /** A button hold is being timed; then 0..1 every 10 ms. */
    void (*holdBegin)();
    void (*holdProgress)(float fraction);
    /** Asks the STM for a soft-off. */
    bool (*sendPowerOff)();
};

enum class PowerGateWake : uint8_t {
    Normal,
    Charge,   ///< powered up only to show the charge screen (PWR_STATE_CHARGE)
};

/** `hooks` is kept by reference. Call before anything below. */
void power_gate_init(const PowerGateHooks &hooks);

/** Returns once the wake is meant. Otherwise the board goes back to its
 *  soft-off and this never returns. */
PowerGateWake power_gate_wait_for_wake();

/** The wake was a power-button hold that lasted long enough. */
bool power_gate_hold_qualified();

/** Writes the soft-off marker once per boot, from any task and any stack. */
void power_gate_arm();

/** The marker is in NVS: this boot belongs to a soft-off still in progress. */
bool power_gate_is_armed();

/** Marker, dark pads, ACK to the STM, restart into the gate. */
[[noreturn]] void power_gate_soft_off();

/** Stops the ULP program a firmware before this restart may have left running
 *  in RTC memory, which this image uses for its own data. */
void power_gate_stop_ulp();
