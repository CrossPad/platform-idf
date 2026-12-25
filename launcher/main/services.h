#pragma once

#include <stdint.h>

/** Settings, the card, the slots, Wi-Fi and the updater: all a launcher does
 *  besides starting firmware. `last` (boot_handover's slot number or kNoSlot)
 *  is the slot whose firmware updates are looked for. NVS is up. */
void services_start(uint8_t last);

/** The menu is up: the check at startup may run, when the user has it on. */
void services_menu_up();

/** A firmware is about to be started: a check in the background ends, given a
 *  second, so the restart does not cut its write to the card. */
void services_stop();

/** For hosts.cpp: the firmware updates are looked for, copies in RAM. */
const char *services_kit();
const char *services_version();
