#pragma once

#include <stdint.h>

/** Settings, the card, the slots, Wi-Fi and the updater: all a launcher does
 *  besides starting firmware. `last` (boot_handover's slot number or kNoSlot)
 *  is the slot whose firmware updates are looked for. NVS is up. */
void services_start(uint8_t last);

/** The card is mounted. One that was not there at the start is asked for again
 *  in the background, every 30 s in the end. */
bool services_card();

/** The menu is up, for the first time or again after a start that failed: the
 *  check at startup may run, when the user has it on. */
void services_menu_up();

/** A download or an install runs: no firmware may be started. */
bool services_downloading();

/** A firmware is about to be started: a check for updates gets a second to
 *  end, one in the background is told to, so the restart does not cut a write
 *  to the card. */
void services_stop();

/** For hosts.cpp: the firmware updates are looked for, copies in RAM. */
const char *services_kit();
const char *services_version();
