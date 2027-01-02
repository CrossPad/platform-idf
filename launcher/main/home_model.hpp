// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file home_model.hpp
 * @brief What the home shows and what its rows do, from the slots, the card's
 *        packages, the catalog and what NVS remembers. No LVGL, no flash, no
 *        network: main/tests/test_launcher_home.cpp.
 */

#include <stddef.h>
#include <stdint.h>

#include "crosspad-gui/launcher/LauncherHome.hpp"
#include "crosspad-gui/launcher/launcher_download.h"
#include "crosspad/fw/FwPackage.hpp"
#include "crosspad/fw/FwStore.hpp"
#include "fw_install_phase.h"
#include "fw_updater.h"

namespace launcher {

using crosspad_gui::LauncherFw;

constexpr uint8_t kNoSlot = 0xFF;
/// NVS "launcher": "recent" and "pads", with their NUL.
constexpr size_t kRecentMax = 3 * crosspad::kFwKitMax;
constexpr size_t kPadsMax = crosspad_gui::kLauncherFwPads * crosspad::kFwKitMax;

/// A package of the card's library, as the scan said.
struct CardFw {
    const char* pkg;
    const char* kit;           ///< "": cannot be shown, an image from before kits
    const char* version;
    const char* displayName;   ///< the manifest's; the kit or the package's name when it has none
    bool ok;                   ///< complete, and for this board
};

struct HomeInput {
    const crosspad::FwSlotInfo* slots = nullptr;   ///< [2]
    const CardFw* card = nullptr;
    size_t cardCount = 0;
    const crosspad::FwStore* store = nullptr;      ///< null: no catalog on the card
    crosspad::FwKitIsBeta isBeta = nullptr;
    uint8_t lastSlot = kNoSlot;                    ///< the slot that ran last
    const char* recent = "";                       ///< "doom full pong", the last one first
    const char* pads = "";                         ///< padsStore()'s
};

/// What stands behind a LauncherFw of the same index.
struct HomeRow {
    char slot;                                          ///< 'A' / 'B' it starts from, 0: only on the card
    char owned[crosspad::kFwPkgVersionMax];             ///< the newest version here, one that did not start included
    char newPkg[crosspad::kFwPackageNameMax];           ///< newVersion's package when it is on the card, else ""
};

/// One row for each kit, the slots' first. `pad` as stored; the caller gives
/// the others theirs (launcherAssignPads()). A slot that holds the launcher is
/// left out, an image without a kit is "slot-a" / "slot-b".
size_t homeBuild(const HomeInput& in, LauncherFw* fw, HomeRow* rows, size_t cap);
int homeFind(const LauncherFw* fw, size_t count, const char* kit);

/// Moves @p kit to the front of "doom full pong". False: it is there already.
bool recentTouch(char* list, size_t cap, const char* kit);

/// Which kit is on which pad, 12 names, '-' for none. A kit that is not here now
/// keeps its pad in @p stored while no other has it. False: nothing changed.
bool padsStore(char* stored, size_t cap, const LauncherFw* fw, size_t count);
/// The firmware goes to the next pad; the one that was there gets its old pad.
void padNext(LauncherFw* fw, size_t count, size_t index);

/// Where a package of @p kit is installed. Never into @p lastGood, the slot to
/// fall back to, nor over the only firmware with a home screen (fw_slots.h).
struct Target {
    char slot;             ///< 0: nowhere
    const char* blocker;   ///< then: the kit to be started once first, it is in the other slot; null: no slot can be written
};
/// @p comesBack: this firmware and the one left in the other slot both hand the
/// next power-up over, so the launcher can put a main firmware back from the
/// card: then the only one may be written over.
Target installTarget(const crosspad::FwSlotInfo slots[2], uint8_t lastGood, const char* kit, bool comesBack = false);
/// Where a download from "Get more apps" goes: an empty slot, so that a press
/// starts it; 0: it stays on the card, and what waits in a slot is left there.
char downloadSlot(const crosspad::FwSlotInfo slots[2], uint8_t lastGood, const char* kit);
/// The same rules for a slot somebody named.
bool mayInstall(const crosspad::FwSlotInfo slots[2], uint8_t lastGood, const char* kit, char slot, bool comesBack = false);

/// Something is in the slot. One flashed over USB has no state in the registry.
inline bool holdsImage(const crosspad::FwSlotInfo& s) {
    return s.state != crosspad::FwSlotState::Empty || s.version[0] != '\0';
}

/// The slot whose firmware updates are looked for: the one that ran last, else
/// a main firmware, else a game, the newer of two. kNoSlot: both are empty.
uint8_t updatesSlot(const crosspad::FwSlotInfo slots[2], uint8_t last);

/// How the launcher comes back after this firmware has been started.
enum class WayBack : uint8_t {
    PowerUp,    ///< by itself, the firmware hands over
    Pad16,      ///< pad 16 held at power-up starts the main firmware in the other slot
    OwnApp,     ///< a main firmware from before the launcher: its Firmware app installs a newer one
    MainFirst,  ///< pad 16 would refuse: the main firmware there came over USB and has not run since. Not started
    None,       ///< a game that keeps the board, and nothing to go back to: not started
};
/// @p other: what is in the other slot while it runs.
WayBack wayBack(bool handsOver, const char* kit, const crosspad::FwSlotInfo& other);

/// The catalog's kits that are not here, in the Store's order.
struct StoreRow { uint8_t kit, version; };
size_t storeRows(const crosspad::FwStore& store, const LauncherFw* fw, size_t count, crosspad::FwKitIsBeta isBeta,
                 StoreRow* out, size_t cap);

/// The words under "Updates" of the home.
crosspad_gui::LauncherUpdates updatesState(fwu_state_t state, bool background, bool online, bool everChecked);

/// How the update checks end, those nobody asked for too: the updater says nothing of a background one, but the
/// Updates page refuses a press while it runs, so it has to say why and what came of it.
class CheckWatch {
public:
    enum class End : uint8_t { None, Worked, Failed, Unfinished };   ///< Unfinished: a background one, without a reason
    /// Each tick. @p background: a check nobody asked for runs. @p lastCheck: fw_updater_last_check().
    End step(fwu_state_t state, bool background, int64_t lastCheck, bool online);

private:
    fwu_state_t was_ = FWU_IDLE, before_ = FWU_IDLE;
    bool background_ = false;
    int64_t last_ = 0;       ///< when the background one began
};

/// The updater's job as the download page has it. @p why holds a Failed's words.
struct Job {
    fwu_state_t state;
    uint8_t percent;
    uint32_t done, total;
    FwInstallPhase phase;
    uint8_t installPercent;
    const char* error;
    bool toCard;          ///< the job ends with the package on the card
};
crosspad_gui::LauncherDownload downloadOf(const Job& job, char* why, size_t whyLen);
/// The same for an install of a package that is on the card.
crosspad_gui::LauncherDownload installOf(FwInstallPhase phase, uint8_t percent, const char* error);

/// The updater's error token in words; "" for none and for a download a person stopped.
void errorWords(const char* token, char* out, size_t n);

/// "just now", "12 min ago" with the minutes known (>= 0), else the day.
void checkedText(int64_t serverTime, int32_t minutesAgo, char* out, size_t n);

} // namespace launcher
