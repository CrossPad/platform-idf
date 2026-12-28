/**
 * @file net_host.h
 * @brief What crosspad-net asks of the firmware it is built into.
 *
 * Each firmware defines one `const NetHost net_host = {...}`: a constant in
 * flash, so there is nothing to register and no order of init to get wrong.
 * A hook that may be null says so.
 */
#pragma once

#include <stdint.h>

namespace crosspad { class CrosspadStatus; }

struct NetHost {
    /** wifiState, wifiConnected and wifiRssi are kept in it. */
    crosspad::CrosspadStatus *status;
    /** False: an app of this firmware owns the radio, every lease is refused. */
    bool radio;
    /** The SD card belongs to the computer on USB: no lease now. Null: never. */
    bool (*transferMode)();
    /** The radios are exclusive: BLE stops `replyDelayMs` from now and stays off
     *  until bleRelease(). True = it was running. The three are null together
     *  in a firmware without BLE. */
    bool (*bleHold)(uint32_t replyDelayMs);
    /** The radio is off again; `restore`: BLE ran at the hold. */
    void (*bleRelease)(bool restore);
    bool (*bleRunning)();
    /** How long the radio stays on after the last lease, ms. 0: 30 s. */
    uint32_t lingerMs;
};

extern const NetHost net_host;
