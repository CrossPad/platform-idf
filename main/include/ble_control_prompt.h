/**
 * @file ble_control_prompt.h
 * @brief Allow / Deny on the device before a Bluetooth peer may use the
 *        companion control service. BLE MIDI asks nothing.
 */
#pragma once

#include <cstdint>
#include "BleControlGate.hpp"

/**
 * May the peer on `connection` (bleCompanionConnection()) send commands? The
 * first call for a connection raises the question and answers Waiting; the
 * main loop is woken when it is settled. Deny, the power click, 13 s and a
 * device with nothing to ask on all give Denied. Main loop only.
 */
crosspad::BleControlGate::State ble_control_prompt_ask(uint32_t connection);

/** True while the question is up: no host may press its buttons. Any task. */
bool ble_control_prompt_active(void);
