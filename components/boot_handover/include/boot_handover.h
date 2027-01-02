/**
 * @file boot_handover.h
 * @brief Who runs after a reset, the launcher or a slot: the board's side of
 *        boot_handover/logic.hpp. The slot functions are for a firmware in
 *        ota_0/ota_1, the launcher functions for the image in the `launcher`
 *        partition (0xC60000).
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_system.h"

#include "boot_handover/flow.hpp"

/** How a slot's content is told from a firmware: the kit id in the image's own
 *  description (fw_image_desc.h). Its project name is every kit's, or a
 *  firmware from before the launcher would refuse the package. Launchers built
 *  before 1.3.0, and the stub, are known by theirs. */
#define LAUNCHER_KIT_ID "launcher"
#define LAUNCHER_PROJECT_NAME "CrossPadLauncher"

/* ── A firmware in a slot ────────────────────────────────────────────── */

/** Right after fw_slots_init(): on a power-up the launcher gets the board, and
 *  this does not return. Otherwise the start is counted and goes on.
 *  `dark`: the soft-off marker is set, this boot goes back to sleep.
 *  `rolledBack`: 0/1, a slot whose rollback nobody was told about, or
 *  boot_handover::kNoSlot. */
void boot_handover_slot_start(bool dark, uint8_t rolledBack);

/** Why the board was reset when the launcher started this slot, for the reset
 *  log: the slot itself only sees the launcher's esp_restart(). */
esp_reset_reason_t boot_handover_reset_reason();

/** There is a launcher to give the board to. Reads flash; from any stack. */
bool boot_handover_launcher_present();

/** The run counts as started after boot_handover::kGoodRunMs. */
void boot_handover_slot_running();

/** The firmware is being switched off: the next power-up starts the launcher
 *  directly. Internal stack only (PowerGateHooks::afterMarker). */
void boot_handover_slot_power_off();

/** Gives the board to the launcher. False: there is none. From any stack. */
bool boot_handover_to_launcher(boot_handover::Cause cause, uint8_t want);

/* ── The launcher ────────────────────────────────────────────────────── */

/** The first statement of app_main(): counts the start, arms a 30 s RTC
 *  watchdog, makes the launcher partition known (any flash write aborts
 *  without it when its table entry stands behind the MD5 one), brings NVS up.
 *  Does not return when the launcher has failed kMaxStarts times in a row or
 *  NVS does not work, and a slot holds a firmware. */
void boot_handover_launcher_begin();

/** The slot this image runs from, boot_handover::kNoSlot for the installed copy. */
uint8_t boot_handover_self();

/** After the wake gate. `wdKnown`/`wd`: REG_ESP_RST_WD_TOTAL. */
boot_handover::LauncherDecision boot_handover_launcher_decide(bool charge, bool wdKnown, uint16_t wd);

/** The menu is up: this start counts as good, the watchdog goes off. */
void boot_handover_launcher_menu_up();

/** This start ends on purpose: soft-off or deep sleep. */
void boot_handover_launcher_off();

/** Starts a slot. False: nothing to start there. */
bool boot_handover_start_slot(uint8_t slot, boot_handover::StartBy by);

/** For a launcher on trial in a slot, its menu state reached: confirms itself,
 *  copies itself to the launcher partition and restarts into it. Returns only
 *  when that failed; the watchdog is off then. */
boot_handover::Install boot_handover_install_self();
