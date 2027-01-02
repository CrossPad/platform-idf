// SPDX-License-Identifier: GPL-3.0-or-later
// What the launcher's home shows and does (launcher/main/home_model.cpp).

#include <cstring>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "home_model.hpp"

using namespace launcher;
using crosspad::FwSlotInfo;
using crosspad::FwSlotState;
using crosspad_gui::LauncherDownloadStage;
using crosspad_gui::LauncherUpdates;

namespace {

FwSlotInfo slot(char label, FwSlotState state, const char* kit, const char* version, const char* package = "") {
    FwSlotInfo s{};
    s.label = label;
    s.state = state;
    strcpy(s.kit, kit);
    strcpy(s.version, version);
    strcpy(s.package, package);
    return s;
}
FwSlotInfo empty(char label) { return slot(label, FwSlotState::Empty, "", ""); }

struct Home {
    FwSlotInfo slots[2] = {empty('A'), empty('B')};
    std::vector<CardFw> card;
    HomeInput in;
    LauncherFw fw[40];
    HomeRow rows[40];
    size_t n = 0;

    void build(size_t cap = 40) {
        in.slots = slots;
        in.card = card.data();
        in.cardCount = card.size();
        n = homeBuild(in, fw, rows, cap);
    }
    const LauncherFw& operator[](const char* kit) {
        const int i = homeFind(fw, n, kit);
        REQUIRE(i >= 0);
        return fw[i];
    }
    const HomeRow& row(const char* kit) {
        const int i = homeFind(fw, n, kit);
        REQUIRE(i >= 0);
        return rows[i];
    }
};

void storeKit(crosspad::FwStore& s, const char* kit, const char* name,
              std::vector<std::pair<const char*, crosspad::FwChannel>> versions,
              crosspad::FwTier tier = crosspad::FwTier::Official) {
    crosspad::FwStoreKit& k = s.kits[s.kitCount++];
    k = {};
    strcpy(k.kit, kit);
    strcpy(k.displayName, name);
    k.tier = tier;
    for (auto& v : versions) {
        strcpy(k.versions[k.count].version, v.first);
        k.versions[k.count].channel = v.second;
        k.versions[k.count++].tier = tier;
    }
}
constexpr auto kStable = crosspad::FwChannel::Stable;
constexpr auto kBeta = crosspad::FwChannel::Beta;

} // namespace

TEST_CASE("a firmware in a slot is ready, one on the card is not") {
    Home h;
    h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.2.1", "full-1.2.1");
    h.card = {{"full-1.2.1", "full", "1.2.1", "CrossPad Studio", true}, {"doom-1.0.0", "doom", "1.0.0", "DOOM", true}};
    h.in.lastSlot = 0;
    h.build();
    REQUIRE(h.n == 2);
    CHECK(h["full"].ready);
    CHECK(h["full"].lastUsed);
    CHECK(h["full"].recent == 1);
    CHECK(std::string(h["full"].name) == "CrossPad Studio");
    CHECK(std::string(h["full"].version) == "1.2.1");
    CHECK(std::string(h["full"].pkg) == "full-1.2.1");
    CHECK(h.row("full").slot == 'A');
    CHECK_FALSE(h["doom"].ready);
    CHECK_FALSE(h["doom"].lastUsed);
    CHECK(h.row("doom").slot == 0);
    CHECK(std::string(h["doom"].newVersion).empty());
}

TEST_CASE("the launcher, a download in flight and an image without a kit") {
    Home h;
    h.slots[0] = slot('A', FwSlotState::Confirmed, "launcher", "0.2.0");
    h.slots[1] = slot('B', FwSlotState::Confirmed, "", "v1.0.1");
    h.card = {{"launcher-0.2.0", "launcher", "0.2.0", "Launcher", true},
              {"pong-1.0.0", "pong", "1.0.0", "Pong", false},
              {"old", "", "1.0.0", "old", true}};
    h.build();
    REQUIRE(h.n == 1);
    CHECK(std::string(h.fw[0].id) == "slot-b");
    CHECK(std::string(h.fw[0].name) == "Firmware in slot B");
    CHECK(h.rows[0].slot == 'B');
}

TEST_CASE("one kit in both slots: the row is what its start starts") {
    Home h;
    SECTION("the one that ran last") {
        h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.2.0");
        h.slots[1] = slot('B', FwSlotState::Confirmed, "full", "1.3.0");
        h.in.lastSlot = 0;
        h.build();
        REQUIRE(h.n == 1);
        CHECK(h.rows[0].slot == 'A');
        CHECK(std::string(h.fw[0].version) == "1.2.0");
        CHECK(std::string(h.rows[0].owned) == "1.3.0");
    }
    SECTION("an update that has just been written") {
        h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.2.0");
        h.slots[1] = slot('B', FwSlotState::Installed, "full", "1.3.0");
        h.in.lastSlot = 0;
        h.build();
        REQUIRE(h.n == 1);
        CHECK(h.rows[0].slot == 'B');
        CHECK(h.fw[0].lastUsed);
    }
    SECTION("not an older one that has just been written") {
        h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.3.0");
        h.slots[1] = slot('B', FwSlotState::Installed, "full", "1.2.0");
        h.in.lastSlot = 0;
        h.build();
        CHECK(h.rows[0].slot == 'A');
    }
    SECTION("never the one that did not start") {
        h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.2.0");
        h.slots[1] = slot('B', FwSlotState::RolledBack, "full", "1.3.0");
        h.in.lastSlot = 1;
        h.build();
        CHECK(h.rows[0].slot == 'A');
        CHECK(h.fw[0].lastUsed);
    }
    SECTION("none ran last: the newer") {
        h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.2.0");
        h.slots[1] = slot('B', FwSlotState::Confirmed, "full", "1.3.0");
        h.build();
        CHECK(h.rows[0].slot == 'B');
    }
}

TEST_CASE("a new version is the catalog's or the card's") {
    Home h;
    crosspad::FwStore store{};
    storeKit(store, "full", "CrossPad Studio", {{"1.4.0-rc1", kBeta}, {"1.3.0", kStable}, {"1.2.0", kStable}});
    h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.2.0");
    h.in.lastSlot = 0;
    h.in.store = &store;

    SECTION("in the catalog: stable, or beta when the kit is on that channel") {
        h.build();
        CHECK(std::string(h["full"].newVersion) == "1.3.0");
        CHECK(std::string(h.row("full").newPkg).empty());
        h.in.isBeta = [](const char* kit, void*) { return !strcmp(kit, "full"); };
        h.build();
        CHECK(std::string(h["full"].newVersion) == "1.4.0-rc1");
    }
    SECTION("on the card already") {
        h.card = {{"full-1.3.0", "full", "1.3.0", "CrossPad Studio", true}};
        h.build();
        CHECK(std::string(h["full"].newVersion) == "1.3.0");
        CHECK(std::string(h.row("full").newPkg) == "full-1.3.0");
    }
    SECTION("one that did not start is not offered again, a newer one is") {
        h.slots[1] = slot('B', FwSlotState::RolledBack, "full", "v1.3.0");
        h.card = {{"full-1.3.0", "full", "1.3.0", "CrossPad Studio", true}};
        h.build();
        CHECK(std::string(h["full"].newVersion).empty());
        storeKit(store, "full2", "x", {});
        strcpy(store.kits[0].versions[0].version, "1.3.1");
        store.kits[0].versions[0].channel = kStable;
        h.build();
        CHECK(std::string(h["full"].newVersion) == "1.3.1");
    }
    SECTION("an older one on the card is none") {
        h.in.store = nullptr;
        h.card = {{"full-1.1.0", "full", "1.1.0", "CrossPad Studio", true}};
        h.build();
        CHECK(std::string(h["full"].newVersion).empty());
        CHECK(std::string(h["full"].pkg) == "full-1.1.0");   // its icon
    }
    SECTION("for one that is only on the card, the newest there is the row") {
        h.card = {{"doom-1.0.0", "doom", "1.0.0", "DOOM", true}, {"doom-1.1.0", "doom", "1.1.0", "DOOM", true}};
        storeKit(store, "doom", "DOOM", {{"1.2.0", kStable}});
        h.build();
        CHECK(std::string(h["doom"].version) == "1.1.0");
        CHECK(std::string(h["doom"].pkg) == "doom-1.1.0");
        CHECK(std::string(h["doom"].newVersion) == "1.2.0");
        CHECK(std::string(h.row("doom").newPkg).empty());
    }
}

TEST_CASE("names: the package's, the catalog's, one known, the kit") {
    Home h;
    crosspad::FwStore store{};
    storeKit(store, "acid", "ACID Box", {{"1.0.0", kStable}});
    h.slots[0] = slot('A', FwSlotState::Confirmed, "acid", "1.0.0");
    h.slots[1] = slot('B', FwSlotState::Confirmed, "full", "1.0.0");
    h.card = {{"zed-1.0.0", "zed", "1.0.0", "zed", true}, {"pong-1.0.0", "pong", "1.0.0", "My Pong", true}};
    h.in.store = &store;
    h.build();
    CHECK(std::string(h["acid"].name) == "ACID Box");
    CHECK(std::string(h["full"].name) == "CrossPad Studio");
    CHECK(std::string(h["zed"].name) == "zed");
    CHECK(std::string(h["pong"].name) == "My Pong");
}

TEST_CASE("the last three, whatever was removed since") {
    Home h;
    h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.0.0");
    h.card = {{"d", "doom", "1.0.0", "DOOM", true}, {"p", "pong", "1.0.0", "Pong", true}, {"r", "reps", "1.0.0", "REPS", true}};
    h.in.lastSlot = 0;
    h.in.recent = "doom gone pong";
    h.build();
    CHECK(h["full"].recent == 1);
    CHECK(h["doom"].recent == 2);
    CHECK(h["pong"].recent == 3);
    CHECK(h["reps"].recent == 0);

    char list[kRecentMax] = "";
    CHECK(recentTouch(list, sizeof(list), "full"));
    CHECK_FALSE(recentTouch(list, sizeof(list), "full"));
    CHECK(recentTouch(list, sizeof(list), "doom"));
    CHECK(recentTouch(list, sizeof(list), "pong"));
    CHECK(std::string(list) == "pong doom full");
    CHECK(recentTouch(list, sizeof(list), "full"));
    CHECK(std::string(list) == "full pong doom");
    CHECK(recentTouch(list, sizeof(list), "reps"));
    CHECK(std::string(list) == "reps full pong");
    CHECK_FALSE(recentTouch(list, sizeof(list), ""));
    for (const char* k : {"abcdefghijklmno", "bbcdefghijklmno", "cbcdefghijklmno"}) recentTouch(list, sizeof(list), k);
    CHECK(std::string(list) == "cbcdefghijklmno bbcdefghijklmno abcdefghijklmno");
    // Something else's bytes: no crash, and a list again.
    strcpy(list, "   x   ");
    CHECK(recentTouch(list, sizeof(list), "full"));
    CHECK(std::string(list) == "full x");
}

TEST_CASE("a firmware keeps its pad") {
    Home h;
    h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.0.0");
    h.card = {{"d", "doom", "1.0.0", "DOOM", true}};
    h.in.pads = "- doom - full pong";
    h.build();
    CHECK(h["doom"].pad == 2);
    CHECK(h["full"].pad == 4);

    char stored[kPadsMax] = "- doom - full pong";
    // pong is not here now: its pad stays its own until another takes it.
    CHECK(padsStore(stored, sizeof(stored), h.fw, h.n));
    CHECK(std::string(stored) == "- doom - full pong - - - - - - -");
    CHECK_FALSE(padsStore(stored, sizeof(stored), h.fw, h.n));
    h.fw[homeFind(h.fw, h.n, "doom")].pad = 5;
    CHECK(padsStore(stored, sizeof(stored), h.fw, h.n));
    CHECK(std::string(stored) == "- - - full doom - - - - - - -");

    // The next pad: a free one, then the other's, who gets the old one; round at the end.
    const size_t full = homeFind(h.fw, h.n, "full"), doom = homeFind(h.fw, h.n, "doom");
    padNext(h.fw, h.n, full);
    CHECK(h.fw[full].pad == 5);
    CHECK(h.fw[doom].pad == 4);
    h.fw[full].pad = 12;
    padNext(h.fw, h.n, full);
    CHECK(h.fw[full].pad == 1);
}

TEST_CASE("pad 12 is \"All\" with more than 12 firmwares") {
    LauncherFw fw[14] = {};
    for (int i = 0; i < 14; ++i) snprintf(fw[i].id, sizeof(fw[i].id), "k%d", i);
    crosspad_gui::launcherAssignPads(fw, 14);
    fw[0].pad = 11;
    fw[10].pad = 1;
    padNext(fw, 14, 0);
    CHECK(fw[0].pad == 1);
    CHECK(fw[10].pad == 11);
    padNext(fw, 14, 13);   // had none
    CHECK(fw[13].pad == 1);
    CHECK(fw[0].pad == 0);
}

TEST_CASE("more firmwares than there is room for") {
    Home h;
    h.slots[0] = slot('A', FwSlotState::Confirmed, "full", "1.0.0");
    h.card = {{"d", "doom", "1.0.0", "DOOM", true}, {"p", "pong", "1.0.0", "Pong", true}};
    h.build(2);
    CHECK(h.n == 2);
}

TEST_CASE("where a package is written") {
    const FwSlotInfo studio = slot('A', FwSlotState::Confirmed, "full", "1.2.0");
    const FwSlotInfo doom = slot('B', FwSlotState::Confirmed, "doom", "1.0.0");

    SECTION("never over the one to fall back to") {
        const FwSlotInfo s[2] = {studio, doom};
        CHECK(installTarget(s, 0, "pong").slot == 'B');
        CHECK(installTarget(s, 0, "full").slot == 'B');
        CHECK(installTarget(s, 1, "full").slot == 'A');
        const FwSlotInfo same[2] = {studio, slot('B', FwSlotState::Confirmed, "minimal", "1.0.0")};
        CHECK(installTarget(same, 1, "pong").slot == 'A');
    }
    SECTION("nor over the only one with a home screen: start that first") {
        const FwSlotInfo s[2] = {studio, doom};
        const Target t = installTarget(s, 1, "doom");
        CHECK(t.slot == 0);
        REQUIRE(t.blocker);
        CHECK(std::string(t.blocker) == "full");
    }
    SECTION("nothing to fall back to: empty, then what did not start, then a game") {
        const FwSlotInfo a[2] = {studio, empty('B')};
        CHECK(installTarget(a, kNoSlot, "full").slot == 'B');
        const FwSlotInfo b[2] = {doom, slot('B', FwSlotState::RolledBack, "pong", "1.0.0")};
        CHECK(installTarget(b, kNoSlot, "reps").slot == 'B');
        const FwSlotInfo c[2] = {studio, doom};
        CHECK(installTarget(c, kNoSlot, "full").slot == 'B');
        const FwSlotInfo d[2] = {slot('A', FwSlotState::Confirmed, "launcher", "0.1"), doom};
        CHECK(installTarget(d, kNoSlot, "reps").slot == 'A');
    }
    SECTION("a download: an empty slot only, what waits in one stays") {
        const FwSlotInfo first[2] = {studio, empty('B')};
        CHECK(downloadSlot(first, 0, "pong") == 'B');
        const FwSlotInfo waits[2] = {studio, slot('B', FwSlotState::Installed, "pong", "1.0.0")};
        CHECK(downloadSlot(waits, 0, "doom") == 0);
        const FwSlotInfo used[2] = {studio, doom};
        CHECK(downloadSlot(used, 0, "pong") == 0);
        const FwSlotInfo usb[2] = {studio, slot('B', FwSlotState::Empty, "minimal", "1.0.0")};
        CHECK(downloadSlot(usb, 0, "pong") == 0);   // came over USB: no state, but it is there
        const FwSlotInfo gameLast[2] = {doom, empty('B')};
        CHECK(downloadSlot(gameLast, 1, "pong") == 0);   // B is the one to fall back to
    }
    SECTION("not the slot that runs") {
        FwSlotInfo s[2] = {studio, doom};
        s[1].running = true;
        s[0].state = FwSlotState::Confirmed;
        const Target t = installTarget(s, 0, "doom");
        CHECK(t.slot == 0);
        CHECK_FALSE(t.blocker);
    }
}

TEST_CASE("a firmware that came over USB, which the registry never heard of, counts like any other") {
    Home h;
    h.slots[0] = slot('A', FwSlotState::Empty, "full", "v1.2.3");
    h.in.lastSlot = 0;
    h.build();
    REQUIRE(h.n == 1);
    CHECK(h["full"].ready);
    CHECK(h.row("full").slot == 'A');

    SECTION("a game does not go over it") {
        CHECK(installTarget(h.slots, kNoSlot, "doom").slot == 'B');
        const FwSlotInfo s[2] = {h.slots[0], slot('B', FwSlotState::Confirmed, "doom", "1.0.0")};
        const Target t = installTarget(s, 1, "pong");
        CHECK(t.slot == 0);
        REQUIRE(t.blocker);
        CHECK(std::string(t.blocker) == "full");
    }
}

TEST_CASE("a slot named by a person follows the same rules") {
    const FwSlotInfo s[2] = {slot('A', FwSlotState::Empty, "full", "v1.2.3"),
                             slot('B', FwSlotState::Confirmed, "doom", "1.0.0")};
    CHECK_FALSE(mayInstall(s, 1, "pong", 'A'));     // the only main firmware
    CHECK_FALSE(mayInstall(s, 1, "pong", 'B'));     // the one to fall back to
    CHECK(mayInstall(s, 1, "full", 'A'));
    CHECK(mayInstall(s, 0, "pong", 'B'));
    CHECK_FALSE(mayInstall(s, 0, "pong", 'C'));
}

TEST_CASE("updates are looked for of what is in the slots, also before any has run") {
    const FwSlotInfo older = slot('A', FwSlotState::Confirmed, "full", "v1.2.2-27-gbb7e8eff");
    const FwSlotInfo newer = slot('B', FwSlotState::Empty, "full", "v1.2.2-39-g2c050a51");
    const FwSlotInfo doom = slot('B', FwSlotState::Confirmed, "doom", "9.0.0");
    const FwSlotInfo none[2] = {empty('A'), empty('B')};
    const FwSlotInfo both[2] = {older, newer}, game[2] = {older, doom}, one[2] = {empty('A'), doom};
    const FwSlotInfo self[2] = {slot('A', FwSlotState::Confirmed, "launcher", "9.0.0"), doom};
    const FwSlotInfo old[2] = {slot('A', FwSlotState::Empty, "", "v1.0.0"), empty('B')};
    CHECK(updatesSlot(both, kNoSlot) == 1);
    CHECK(updatesSlot(both, 0) == 0);          // the one that ran last
    CHECK(updatesSlot(game, kNoSlot) == 0);    // the main firmware before a game
    CHECK(updatesSlot(game, 1) == 1);
    CHECK(updatesSlot(one, kNoSlot) == 1);
    CHECK(updatesSlot(one, 0) == 1);           // nothing left where the last one was
    CHECK(updatesSlot(self, kNoSlot) == 1);
    CHECK(updatesSlot(none, kNoSlot) == kNoSlot);
    CHECK(updatesSlot(old, kNoSlot) == kNoSlot);   // an image without a kit has no updates
}

TEST_CASE("a firmware that keeps the board is started only with a way back") {
    const FwSlotInfo studio = slot('A', FwSlotState::Confirmed, "full", "1.2.2");
    CHECK(wayBack(true, "doom", studio) == WayBack::PowerUp);
    CHECK(wayBack(true, "doom", empty('A')) == WayBack::PowerUp);
    CHECK(wayBack(false, "doom", studio) == WayBack::Pad16);
    // Came over USB and has not run since: pad 16's recovery refuses a slot the registry does not know.
    CHECK(wayBack(false, "doom", slot('A', FwSlotState::Empty, "full", "v1.2.3")) == WayBack::MainFirst);
    CHECK(wayBack(false, "doom", slot('A', FwSlotState::Installed, "full", "1.2.3")) == WayBack::Pad16);
    CHECK(wayBack(false, "doom", slot('A', FwSlotState::Empty, "pong", "v1.0.0")) == WayBack::None);
    CHECK(wayBack(false, "doom", slot('A', FwSlotState::RolledBack, "full", "1.2.2")) == WayBack::None);
    CHECK(wayBack(false, "doom", slot('A', FwSlotState::Confirmed, "pong", "1.0.0")) == WayBack::None);
    CHECK(wayBack(false, "doom", empty('A')) == WayBack::None);
    CHECK(wayBack(false, "full", empty('B')) == WayBack::OwnApp);
    CHECK(wayBack(false, "", studio) == WayBack::None);   // from before kits: pad 16 may not be known to it
}

TEST_CASE("the Store lists what is not here") {
    crosspad::FwStore store{};
    storeKit(store, "zed", "Zed", {{"1.0.0", kStable}}, crosspad::FwTier::Community);
    storeKit(store, "pong", "Pong", {{"1.1.0-rc1", kBeta}, {"1.0.0", kStable}});
    storeKit(store, "doom", "DOOM", {{"1.0.0", kStable}});
    storeKit(store, "launcher", "Launcher", {{"1.0.0", kStable}});
    storeKit(store, "none", "None", {});
    Home h;
    h.slots[0] = slot('A', FwSlotState::Confirmed, "doom", "1.0.0");
    h.build();
    StoreRow rows[8];
    REQUIRE(storeRows(store, h.fw, h.n, nullptr, rows, 8) == 2);
    CHECK(std::string(store.kits[rows[0].kit].kit) == "pong");
    CHECK(std::string(store.kits[rows[0].kit].versions[rows[0].version].version) == "1.0.0");
    CHECK(std::string(store.kits[rows[1].kit].kit) == "zed");
    CHECK(storeRows(store, h.fw, h.n, nullptr, rows, 1) == 1);
}

TEST_CASE("the updates' line") {
    CHECK(updatesState(FWU_CHECKING, false, true, false) == LauncherUpdates::Checking);
    CHECK(updatesState(FWU_CHECKING, false, false, true) == LauncherUpdates::Checking);
    CHECK(updatesState(FWU_IDLE, false, false, true) == LauncherUpdates::NoWifi);
    CHECK(updatesState(FWU_IDLE, false, true, true) == LauncherUpdates::Done);
    CHECK(updatesState(FWU_IDLE, false, true, false) == LauncherUpdates::Off);
    // It found nothing out: "all up to date" would not be true.
    CHECK(updatesState(FWU_FAILED, false, true, true) == LauncherUpdates::Off);
    // One that nobody asked for refuses a press, so it is shown too.
    CHECK(updatesState(FWU_IDLE, true, true, true) == LauncherUpdates::Checking);
}

TEST_CASE("the end of a check, a background one's too") {
    using End = CheckWatch::End;
    CheckWatch w;
    CHECK(w.step(FWU_IDLE, false, 0, true) == End::None);
    SECTION("a person's") {
        CHECK(w.step(FWU_CHECKING, false, 0, true) == End::None);
        CHECK(w.step(FWU_CHECKING, false, 0, true) == End::None);
        SECTION("works") { CHECK(w.step(FWU_AVAILABLE, false, 7, true) == End::Worked); }
        SECTION("fails") { CHECK(w.step(FWU_FAILED, false, 0, true) == End::Failed); }
        SECTION("is ended by a restart") { CHECK(w.step(FWU_IDLE, false, 0, true) == End::None); }
    }
    SECTION("a background one") {
        CHECK(w.step(FWU_IDLE, true, 5, true) == End::None);
        SECTION("works") {
            CHECK(w.step(FWU_UP_TO_DATE, true, 9, true) == End::None);    // its result is out, it still runs
            CHECK(w.step(FWU_UP_TO_DATE, false, 9, true) == End::Worked);
            CHECK(w.step(FWU_UP_TO_DATE, true, 9, true) == End::None);    // and again, the same result
            CHECK(w.step(FWU_UP_TO_DATE, false, 11, true) == End::Worked);
        }
        SECTION("works without a date") { CHECK(w.step(FWU_AVAILABLE, false, 5, true) == End::Worked); }
        SECTION("brings nothing") {
            CHECK(w.step(FWU_IDLE, false, 5, true) == End::Unfinished);
            CHECK(w.step(FWU_IDLE, false, 5, true) == End::None);         // said once
        }
        SECTION("had no Wi-Fi") { CHECK(w.step(FWU_IDLE, false, 5, false) == End::None); }
        SECTION("a person's follows at once") {
            CHECK(w.step(FWU_CHECKING, false, 5, true) == End::None);
            CHECK(w.step(FWU_FAILED, false, 5, true) == End::Failed);
        }
    }
}

TEST_CASE("the download page tells what the job does") {
    char why[64];
    Job j{};
    j.phase = FwInstallPhase::Done;   // of an install before this one
    j.error = "";
    j.state = FWU_DOWNLOADING;
    j.percent = 40;
    j.done = 4;
    j.total = 10;
    auto d = downloadOf(j, why, sizeof(why));
    CHECK(d.stage == LauncherDownloadStage::Download);
    CHECK(d.percent == 40);
    CHECK(d.done == 4);
    CHECK(d.total == 10);

    j.state = FWU_INSTALLING;
    CHECK(downloadOf(j, why, sizeof(why)).stage == LauncherDownloadStage::Check);
    j.phase = FwInstallPhase::Verifying;
    CHECK(downloadOf(j, why, sizeof(why)).stage == LauncherDownloadStage::Check);
    j.phase = FwInstallPhase::Writing;
    j.installPercent = 70;
    d = downloadOf(j, why, sizeof(why));
    CHECK(d.stage == LauncherDownloadStage::Save);
    CHECK(d.percent == 70);

    j.state = FWU_READY_TO_RESTART;
    CHECK(downloadOf(j, why, sizeof(why)).stage == LauncherDownloadStage::Done);
    j.toCard = true;
    for (fwu_state_t s : {FWU_AVAILABLE, FWU_IDLE, FWU_UP_TO_DATE}) {
        j.state = s;
        d = downloadOf(j, why, sizeof(why));
        CHECK(d.stage == LauncherDownloadStage::Done);
        CHECK(std::string(d.why) == "On the SD card");
    }

    j.state = FWU_FAILED;
    j.error = "card_full";
    d = downloadOf(j, why, sizeof(why));
    CHECK(d.stage == LauncherDownloadStage::Failed);
    CHECK(std::string(d.why) == "the SD card is full");

    CHECK(installOf(FwInstallPhase::Verifying, 0, "").stage == LauncherDownloadStage::Check);
    CHECK(installOf(FwInstallPhase::Writing, 5, "").percent == 5);
    CHECK(installOf(FwInstallPhase::Done, 100, "").stage == LauncherDownloadStage::Done);
    d = installOf(FwInstallPhase::Failed, 0, "battery low, no charger");
    CHECK(d.stage == LauncherDownloadStage::Failed);
    CHECK(std::string(d.why) == "battery low, no charger");
}

TEST_CASE("errors in words") {
    char w[64];
    auto words = [&](const char* token) { errorWords(token, w, sizeof(w)); return std::string(w); };
    CHECK(words("") == "");
    CHECK(words("cancelled") == "");
    CHECK(words("no_mem:job_task") == "not enough memory");
    CHECK(words("no_mem") == "not enough memory for Wi-Fi");
    CHECK(words("catalog:network") == "crosspad.app did not answer");
    CHECK(words("install:battery_low,_no_charger") == "battery low, no charger");
    CHECK(words("something_new") == "something new");
    CHECK(words("sha:image") == "the download was damaged");
    char tiny[8];
    errorWords("card_full", tiny, sizeof(tiny));
    CHECK(std::string(tiny) == "the SD ");
}

TEST_CASE("when it was checked") {
    char t[32];
    auto text = [&](int64_t at, int32_t min) { checkedText(at, min, t, sizeof(t)); return std::string(t); };
    CHECK(text(0, 0) == "just now");
    CHECK(text(0, 5) == "5 min ago");
    CHECK(text(0, 125) == "2 h ago");
    CHECK(text(0, 60 * 24 * 3) == "3 days ago");
    CHECK(text(1766707200, -1) == "2025-12-26");
    CHECK(text(951782400, -1) == "2000-02-29");
    CHECK(text(0, -1) == "");
}

TEST_CASE("the only main firmware gives way when the launcher comes back from both") {
    const FwSlotInfo s[2] = {slot('A', FwSlotState::Confirmed, "beatflow", "v1.2.6"),
                             slot('B', FwSlotState::Confirmed, "full", "v1.2.6")};
    CHECK(installTarget(s, 0, "synth").slot == 0);          // the launcher may not come back: started once first
    CHECK(installTarget(s, 0, "synth", true).slot == 'B');
    CHECK_FALSE(mayInstall(s, 0, "synth", 'B'));
    CHECK(mayInstall(s, 0, "synth", 'B', true));
    CHECK_FALSE(mayInstall(s, 0, "synth", 'A', true));      // still the one to fall back to
}
