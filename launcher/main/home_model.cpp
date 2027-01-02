// SPDX-License-Identifier: GPL-3.0-or-later
#include "home_model.hpp"

#include <stdio.h>
#include <string.h>

#include "crosspad/fw/Semver.hpp"
#include "fw_main_kit.h"

using crosspad::compareVersionText;
using crosspad::FwSlotInfo;
using crosspad::FwSlotState;
using crosspad_gui::LauncherDownload;
using crosspad_gui::LauncherDownloadStage;
using crosspad_gui::LauncherUpdates;

namespace launcher {

namespace {

constexpr char kLauncherKit[] = "launcher";

template <size_t N>
void copy(char (&out)[N], const char* text) { snprintf(out, N, "%s", text); }

/* The names of the kits CrossPad makes, for an image that was flashed over USB
 * and is in no catalog this board has seen. */
const char* knownName(const char* kit) {
    static constexpr const char* kNames[][2] = {
        {"full", "CrossPad Studio"}, {"minimal", "CrossPad Minimal"}, {"doom", "DOOM"}, {"pong", "Pong"},
        {"reps", "REPS"}, {"fxpad", "FX Pad"}, {"acid", "ACID"}, {"drift", "Drift"}, {"grain", "GRAIN"},
        {"sdr", "SDR"},
    };
    for (const auto& n : kNames)
        if (!strcmp(kit, n[0])) return n[1];
    return nullptr;
}

bool shown(const FwSlotInfo& s) { return holdsImage(s) && strcmp(s.kit, kLauncherKit) != 0; }
bool shown(const CardFw& c) { return c.ok && c.kit[0] && strcmp(c.kit, kLauncherKit) != 0; }

/* Which of two slots with the same kit its row is. */
bool betterSlot(const FwSlotInfo& a, const FwSlotInfo& b, bool aLast, bool bLast) {
    const bool aFailed = a.state == FwSlotState::RolledBack, bFailed = b.state == FwSlotState::RolledBack;
    if (aFailed != bFailed) return bFailed;
    const int newer = compareVersionText(a.version, b.version);
    if (newer > 0 && a.state == FwSlotState::Installed) return true;    // an update nobody has started yet
    if (newer < 0 && b.state == FwSlotState::Installed) return false;
    if (aLast != bLast) return aLast;
    return newer > 0;
}

/* The words of a list that spaces part; false at its end. */
bool nextWord(const char*& p, char (&word)[crosspad::kFwKitMax]) {
    while (*p == ' ') ++p;
    if (!*p) return false;
    size_t n = 0;
    for (; *p && *p != ' '; ++p)
        if (n + 1 < sizeof(word)) word[n++] = *p;
    word[n] = '\0';
    return true;
}

void setName(LauncherFw& fw, const HomeInput& in) {
    for (size_t i = 0; i < in.cardCount; ++i) {
        const CardFw& c = in.card[i];
        // The scan puts the kit or the package's name where a manifest has none.
        if (!shown(c) || strcmp(c.kit, fw.id) || !c.displayName[0] || !strcmp(c.displayName, c.kit) ||
            !strcmp(c.displayName, c.pkg)) continue;
        copy(fw.name, c.displayName);
        return;
    }
    const crosspad::FwStoreKit* k = in.store ? crosspad::fwStoreFind(*in.store, fw.id) : nullptr;
    if (k && k->displayName[0] && strcmp(k->displayName, fw.id)) copy(fw.name, k->displayName);
    else if (const char* known = knownName(fw.id)) copy(fw.name, known);
    else if (!fw.name[0]) copy(fw.name, fw.id);
}

/* The icon's: the package the slot was written from, else any of the kit. */
void setPackage(LauncherFw& fw, const HomeInput& in, const char* slotPkg) {
    const CardFw* best = nullptr;
    for (size_t i = 0; i < in.cardCount; ++i) {
        const CardFw& c = in.card[i];
        if (!shown(c) || strcmp(c.kit, fw.id)) continue;
        if (!strcmp(c.pkg, slotPkg)) { best = &c; break; }
        if (!best || compareVersionText(best->version, c.version) < 0) best = &c;
    }
    copy(fw.pkg, best ? best->pkg : "");
}

/* What there is newer than the row: the catalog's when it is newer than all
 * there is here, else a package that is on the card already. */
void setNewVersion(LauncherFw& fw, HomeRow& row, const HomeInput& in) {
    if (in.store) {
        crosspad::FwOwned owned{};
        copy(owned.kit, fw.id);
        copy(owned.version, row.owned);
        crosspad::FwUpdateRow update;
        if (crosspad::fwStoreUpdates(*in.store, &owned, 1, in.isBeta ? in.isBeta : [](const char*, void*) { return false; },
                                     nullptr, &update, 1) == 1) {
            copy(fw.newVersion, in.store->kits[update.kit].versions[update.version].version);
            return;
        }
    }
    const char* best = fw.version;
    for (size_t i = 0; i < in.cardCount; ++i) {
        const CardFw& c = in.card[i];
        if (!shown(c) || strcmp(c.kit, fw.id) || compareVersionText(best, c.version) >= 0) continue;
        bool failed = false;
        for (int s = 0; s < 2; ++s)
            failed |= in.slots[s].state == FwSlotState::RolledBack && !strcmp(in.slots[s].kit, fw.id) &&
                      compareVersionText(in.slots[s].version, c.version) == 0;
        if (failed) continue;
        best = c.version;
        copy(fw.newVersion, c.version);
        copy(row.newPkg, c.pkg);
    }
}

} // namespace

int homeFind(const LauncherFw* fw, size_t count, const char* kit) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(fw[i].id, kit)) return static_cast<int>(i);
    return -1;
}

size_t homeBuild(const HomeInput& in, LauncherFw* fw, HomeRow* rows, size_t cap) {
    size_t n = 0;
    auto rowOf = [&](const char* id) -> int {
        const int at = homeFind(fw, n, id);
        if (at >= 0) return at;
        if (n == cap) return -1;
        fw[n] = {};
        rows[n] = {};
        copy(fw[n].id, id);
        return static_cast<int>(n++);
    };
    auto own = [&](int i, const char* version) {
        if (!rows[i].owned[0] || compareVersionText(rows[i].owned, version) < 0) copy(rows[i].owned, version);
    };

    for (int s = 0; s < 2; ++s) {
        const FwSlotInfo& slot = in.slots[s];
        if (!shown(slot)) continue;
        const int i = rowOf(slot.kit[0] ? slot.kit : s ? "slot-b" : "slot-a");
        if (i < 0) continue;
        own(i, slot.version);
        const int other = rows[i].slot ? rows[i].slot - 'A' : -1;
        if (s == in.lastSlot || other == in.lastSlot) fw[i].lastUsed = true;
        if (other >= 0 && !betterSlot(slot, in.slots[other], s == in.lastSlot, other == in.lastSlot)) continue;
        rows[i].slot = static_cast<char>('A' + s);
        fw[i].ready = true;
        copy(fw[i].version, slot.version);
        if (!slot.kit[0]) snprintf(fw[i].name, sizeof(fw[i].name), "Firmware in slot %c", 'A' + s);
    }
    for (size_t c = 0; c < in.cardCount; ++c) {
        if (!shown(in.card[c])) continue;
        const int i = rowOf(in.card[c].kit);
        if (i < 0) continue;
        own(i, in.card[c].version);
        if (!fw[i].ready && (!fw[i].version[0] || compareVersionText(fw[i].version, in.card[c].version) < 0))
            copy(fw[i].version, in.card[c].version);
    }

    for (size_t i = 0; i < n; ++i) {
        setPackage(fw[i], in, fw[i].ready ? in.slots[rows[i].slot - 'A'].package : "");
        setName(fw[i], in);
        setNewVersion(fw[i], rows[i], in);
        if (fw[i].lastUsed) fw[i].recent = 1;
    }
    char word[crosspad::kFwKitMax];
    uint8_t place = 1;
    for (const char* p = in.recent; place <= 3 && nextWord(p, word);) {
        const int i = homeFind(fw, n, word);
        if (i < 0 || fw[i].recent) continue;
        // The last used one has the first place, wherever the list has it.
        for (size_t k = 0; k < n; ++k)
            if (fw[k].lastUsed && place == 1) place = 2;
        fw[i].recent = place++;
    }
    uint8_t pad = 1;
    for (const char* p = in.pads; pad <= crosspad_gui::kLauncherFwPads && nextWord(p, word); ++pad) {
        const int i = homeFind(fw, n, word);
        if (i >= 0 && !fw[i].pad) fw[i].pad = pad;
    }
    return n;
}

bool recentTouch(char* list, size_t cap, const char* kit) {
    if (!kit[0]) return false;
    char next[kRecentMax], word[crosspad::kFwKitMax];
    int len = snprintf(next, sizeof(next), "%s", kit);
    size_t words = 1;
    for (const char* p = list; words < 3 && nextWord(p, word);) {
        if (!strcmp(word, kit)) continue;
        len += snprintf(next + len, sizeof(next) - len, " %s", word);
        ++words;
    }
    if (!strcmp(next, list) || static_cast<size_t>(len) >= cap) return false;
    memcpy(list, next, len + 1);
    return true;
}

bool padsStore(char* stored, size_t cap, const LauncherFw* fw, size_t count) {
    char next[kPadsMax], word[crosspad::kFwKitMax];
    size_t len = 0;
    const char* p = stored;
    for (uint8_t pad = 1; pad <= crosspad_gui::kLauncherFwPads; ++pad) {
        if (!nextWord(p, word)) copy(word, "-");
        const char* id = homeFind(fw, count, word) < 0 ? word : "-";
        for (size_t i = 0; i < count; ++i)
            if (fw[i].pad == pad) id = fw[i].id;
        len += snprintf(next + len, sizeof(next) - len, "%s%s", len ? " " : "", id);
    }
    if (!strcmp(next, stored) || len >= cap) return false;
    memcpy(stored, next, len + 1);
    return true;
}

void padNext(LauncherFw* fw, size_t count, size_t index) {
    const uint8_t pads = count > crosspad_gui::kLauncherFwPads ? crosspad_gui::kLauncherFwPads - 1
                                                               : crosspad_gui::kLauncherFwPads;
    const uint8_t was = fw[index].pad;
    const uint8_t next = was >= pads ? 1 : was + 1;
    for (size_t i = 0; i < count; ++i)
        if (fw[i].pad == next) fw[i].pad = was;
    fw[index].pad = next;
}

uint8_t updatesSlot(const FwSlotInfo slots[2], uint8_t last) {
    auto may = [&](uint8_t s) { return shown(slots[s]) && slots[s].kit[0] && slots[s].version[0]; };
    if (last < 2 && may(last)) return last;
    if (!may(0) || !may(1)) return may(0) ? 0 : may(1) ? 1 : kNoSlot;
    const bool mainA = fw_kit_is_main(slots[0].kit), mainB = fw_kit_is_main(slots[1].kit);
    if (mainA != mainB) return mainA ? 0 : 1;
    return compareVersionText(slots[0].version, slots[1].version) < 0 ? 1 : 0;
}

WayBack wayBack(bool handsOver, const char* kit, const FwSlotInfo& other) {
    if (handsOver) return WayBack::PowerUp;
    if (fw_kit_is_main(kit)) return WayBack::OwnApp;
    // An image without a kit is older than pad 16's recovery.
    if (!kit[0] || !shown(other) || !fw_kit_is_main(other.kit) || other.state == FwSlotState::RolledBack)
        return WayBack::None;
    return other.state == FwSlotState::Empty ? WayBack::MainFirst : WayBack::Pad16;
}

/* Writing slot `s` with `kit` would leave no firmware with a home screen. */
static bool lastMain(const FwSlotInfo slots[2], uint8_t s, const char* kit) {
    return shown(slots[s]) && fw_kit_is_main(slots[s].kit) && !fw_kit_is_main(slots[1 - s].kit) && !fw_kit_is_main(kit);
}

bool mayInstall(const FwSlotInfo slots[2], uint8_t lastGood, const char* kit, char slot, bool comesBack) {
    if (slot != 'A' && slot != 'B') return false;
    const uint8_t s = slot - 'A';
    return s != lastGood && !slots[s].running && (comesBack || !lastMain(slots, s, kit));
}

Target installTarget(const FwSlotInfo slots[2], uint8_t lastGood, const char* kit, bool comesBack) {
    Target best{0, nullptr};
    int bestRank = 99;
    const char* blocker = nullptr;
    for (uint8_t s = 0; s < 2; ++s) {
        const FwSlotInfo& slot = slots[s];
        if (s == lastGood || slot.running) continue;
        const bool holds = shown(slot);
        const bool home = holds && fw_kit_is_main(slot.kit);
        if (!comesBack && lastMain(slots, s, kit)) {
            blocker = slot.kit;
            continue;
        }
        const int rank = !holds ? 0 : slot.state == FwSlotState::RolledBack ? 1 : home ? 3 : 2;
        if (rank >= bestRank) continue;
        bestRank = rank;
        best.slot = static_cast<char>('A' + s);
    }
    if (!best.slot) best.blocker = blocker;
    return best;
}

char downloadSlot(const FwSlotInfo slots[2], uint8_t lastGood, const char* kit) {
    const char slot = installTarget(slots, lastGood, kit).slot;   // an empty one before any other
    return slot && !holdsImage(slots[slot - 'A']) ? slot : 0;
}

size_t storeRows(const crosspad::FwStore& store, const LauncherFw* fw, size_t count, crosspad::FwKitIsBeta isBeta,
                 StoreRow* out, size_t cap) {
    uint8_t order[crosspad::kFwCatalogKits];
    size_t community = 0, n = 0;
    const size_t kits = crosspad::fwStoreOrder(store, order, crosspad::kFwCatalogKits, &community);
    for (size_t i = 0; i < kits && n < cap; ++i) {
        const crosspad::FwStoreKit& k = store.kits[order[i]];
        if (!strcmp(k.kit, kLauncherKit) || homeFind(fw, count, k.kit) >= 0) continue;
        const bool beta = isBeta && isBeta(k.kit, nullptr);
        const int v = crosspad::fwShownVersion(k, beta ? crosspad::FwChannel::Beta : crosspad::FwChannel::Stable);
        if (v >= 0) out[n++] = {order[i], static_cast<uint8_t>(v)};
    }
    return n;
}

LauncherUpdates updatesState(fwu_state_t state, bool background, bool online, bool everChecked) {
    if (state == FWU_CHECKING || background) return LauncherUpdates::Checking;
    if (!online) return LauncherUpdates::NoWifi;
    return everChecked && state != FWU_FAILED ? LauncherUpdates::Done : LauncherUpdates::Off;
}

CheckWatch::End CheckWatch::step(fwu_state_t state, bool background, int64_t lastCheck, bool online) {
    End end = End::None;
    if (background && !background_) {
        before_ = was_;
        last_ = lastCheck;
    } else if (background_ && !background && state != FWU_CHECKING) {
        // Only one that worked sets a time or a state; without Wi-Fi there was none to speak of.
        const bool worked = lastCheck != last_ || (state != before_ && state != FWU_FAILED && state != FWU_IDLE);
        end = worked ? End::Worked : online ? End::Unfinished : End::None;
    } else if (was_ == FWU_CHECKING && state != FWU_CHECKING) {
        end = state == FWU_FAILED ? End::Failed : state == FWU_IDLE ? End::None : End::Worked;
    }
    was_ = state;
    background_ = background;
    return end;
}

LauncherDownload downloadOf(const Job& job, char* why, size_t whyLen) {
    LauncherDownload d;
    switch (job.state) {
        case FWU_INSTALLING:
            // The install's own state is the last one's until its task has begun.
            if (job.phase == FwInstallPhase::Writing) return installOf(job.phase, job.installPercent, "");
            d.stage = LauncherDownloadStage::Check;
            break;
        case FWU_READY_TO_RESTART:
            d.stage = LauncherDownloadStage::Done;
            break;
        case FWU_FAILED:
            d.stage = LauncherDownloadStage::Failed;
            errorWords(job.error, why, whyLen);
            d.why = why;
            break;
        case FWU_CHECKING:
        case FWU_DOWNLOADING:
            d.percent = job.percent;
            d.done = job.done;
            d.total = job.total;
            break;
        case FWU_IDLE:
        case FWU_UP_TO_DATE:
        case FWU_AVAILABLE:
            d.stage = LauncherDownloadStage::Done;
            if (job.toCard) d.why = "On the SD card";
            break;
    }
    return d;
}

LauncherDownload installOf(FwInstallPhase phase, uint8_t percent, const char* error) {
    LauncherDownload d;
    d.stage = LauncherDownloadStage::Check;
    d.percent = percent;
    if (phase == FwInstallPhase::Writing) d.stage = LauncherDownloadStage::Save;
    if (phase == FwInstallPhase::Done) d.stage = LauncherDownloadStage::Done;
    if (phase == FwInstallPhase::Failed) {
        d.stage = LauncherDownloadStage::Failed;
        d.why = error;
    }
    return d;
}

void errorWords(const char* token, char* out, size_t n) {
    static constexpr const char* kWords[][2] = {
        {FWU_ERROR_CANCELLED, ""},
        {"disabled", "Wi-Fi is off"},
        {"no_network", "no Wi-Fi network in reach"},
        {"auth", "wrong Wi-Fi password"},
        {"timeout", "no answer from the Wi-Fi"},
        {"wifi_timeout", "no answer from the Wi-Fi"},
        {"lost", "the Wi-Fi connection was lost"},
        {"card_full", "the SD card is full"},
        {"no_card", "no SD card"},
        {"signature", "not signed by CrossPad"},
        {"mismatch", "not made for this CrossPad"},
        {"sha", "the download was damaged"},
        {"network", "the connection was interrupted"},
        {"blocked", "not offered for this CrossPad"},
        {"bad_args", "no such version"},
        {"not_in_catalog", "no such version"},
        {"busy", "another job runs, try again"},
        {"http", "crosspad.app refused the request"},
        {"parse", "crosspad.app's answer is not readable"},
        {"io", "the SD card could not be written"},
        {"no_mem", "not enough memory for Wi-Fi"},   // the radio's; a job's own is "no_mem:..."
        {"catalog", "crosspad.app did not answer"},
    };
    const char* colon = strchr(token, ':');
    const size_t head = colon ? static_cast<size_t>(colon - token) : strlen(token);
    if (colon && !strncmp(token, "no_mem", head)) {
        snprintf(out, n, "not enough memory");
        return;
    }
    for (const auto& w : kWords)
        if (strlen(w[0]) == head && !strncmp(token, w[0], head)) {
            snprintf(out, n, "%s", w[1]);
            return;
        }
    // install:<reason> is words already, with '_' for each space.
    snprintf(out, n, "%s", colon && !strncmp(token, "install", head) ? colon + 1 : token);
    for (char* c = out; *c; ++c)
        if (*c == '_') *c = ' ';
}

void checkedText(int64_t serverTime, int32_t minutesAgo, char* out, size_t n) {
    if (minutesAgo >= 0) {
        if (minutesAgo < 1) snprintf(out, n, "just now");
        else if (minutesAgo < 60) snprintf(out, n, "%d min ago", static_cast<int>(minutesAgo));
        else if (minutesAgo < 48 * 60) snprintf(out, n, "%d h ago", static_cast<int>(minutesAgo / 60));
        else snprintf(out, n, "%d days ago", static_cast<int>(minutesAgo / (24 * 60)));
        return;
    }
    if (serverTime <= 0) {
        if (n) out[0] = '\0';
        return;
    }
    // Days to a date, with the year beginning in March (Howard Hinnant's civil_from_days()).
    const uint32_t z = static_cast<uint32_t>(serverTime / 86400) + 719468;
    const uint32_t era = z / 146097, doe = z % 146097;
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const uint32_t day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    snprintf(out, n, "%04u-%02u-%02u", static_cast<unsigned>(yoe + era * 400 + (month <= 2)),
             static_cast<unsigned>(month), static_cast<unsigned>(day));
}

} // namespace launcher
