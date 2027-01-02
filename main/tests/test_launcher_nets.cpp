// SPDX-License-Identifier: GPL-3.0-or-later
// The Wi-Fi page's networks (launcher/main/nets.cpp).

#include <cstring>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "nets.hpp"

using namespace launcher;
using crosspad::WifiFail;
using crosspad::WifiLinkState;
using crosspad_gui::LauncherNet;
using crosspad_gui::LauncherNetState;

namespace {
wifi_ap_t ap(const char* ssid, uint8_t auth = 3) {
    wifi_ap_t a{};
    strncpy(a.ssid, ssid, sizeof(a.ssid) - 1);
    a.rssi = -50;
    a.auth = auth;
    return a;
}
struct Nets {
    std::vector<wifi_ap_t> aps;
    crosspad::WifiNetworkList saved;
    NetAsk ask;
    NetsInput in;
    LauncherNet out[kNetsMax];
    size_t n = 0;
    void build(size_t cap = kNetsMax) {
        in.aps = aps.data();
        in.apCount = aps.size();
        in.saved = &saved;
        in.ask = &ask;
        n = netsBuild(in, out, cap);
    }
    std::string names() {
        std::string s;
        for (size_t i = 0; i < n; ++i) s += (i ? "," : "") + std::string(out[i].ssid);
        return s;
    }
};
} // namespace

TEST_CASE("each network once, with what is known of it") {
    Nets t;
    t.aps = {ap("home"), ap("cafe", 0), ap("other")};
    t.saved.put("away", "password1");
    t.saved.put("home", "password2");
    t.build();
    CHECK(t.names() == "home,cafe,other,away");
    CHECK(t.out[0].state == LauncherNetState::Saved);
    CHECK(t.out[0].kept);
    CHECK(t.out[1].open);
    CHECK_FALSE(t.out[1].kept);
    CHECK(t.out[2].state == LauncherNetState::New);
    CHECK_FALSE(t.out[2].open);
    CHECK(t.out[3].kept);
    t.build(2);
    CHECK(t.n == 2);
}

TEST_CASE("the one in use is first, out of the scan's sight too") {
    Nets t;
    t.aps = {ap("a"), ap("home")};
    t.saved.put("home", "password2");
    t.in.state = WifiLinkState::Up;
    t.in.ssid = "home";
    t.build();
    CHECK(t.names() == "home,a");
    CHECK(t.out[0].state == LauncherNetState::Connected);
    t.aps.clear();
    t.build();
    CHECK(t.names() == "home");
    t.in.state = WifiLinkState::Connecting;
    t.build();
    CHECK(t.out[0].state == LauncherNetState::Connecting);
    // Off: the link's name is only the last one it had.
    t.in.state = WifiLinkState::Off;
    t.build();
    CHECK(t.out[0].state == LauncherNetState::Saved);
}

TEST_CASE("a join: connecting from the tap to its answer") {
    Nets t;
    t.aps = {ap("old"), ap("new")};
    t.saved.put("old", "password1");
    t.in.state = WifiLinkState::Up;
    t.in.ssid = "old";
    t.ask.ask("new", 1000);
    t.ask.poll(WifiLinkState::Up, "old", WifiFail::None, 1100);   // the link has not looked yet
    t.build();
    CHECK(t.names() == "new,old");
    CHECK(t.out[0].state == LauncherNetState::Connecting);
    CHECK(t.out[1].state == LauncherNetState::Saved);   // not two in use

    t.ask.poll(WifiLinkState::Connecting, "new", WifiFail::None, 1300);
    SECTION("yes") {
        t.ask.poll(WifiLinkState::Up, "new", WifiFail::None, 4000);
        CHECK(std::string(t.ask.wanted()).empty());
        CHECK(std::string(t.ask.failed()).empty());
        t.in.ssid = "new";
        t.build();
        CHECK(t.out[0].state == LauncherNetState::Connected);
    }
    SECTION("a wrong password") {
        t.ask.poll(WifiLinkState::Failed, "new", WifiFail::Auth, 4000);
        CHECK(std::string(t.ask.wanted()).empty());
        t.in.state = WifiLinkState::Failed;
        t.in.ssid = "new";
        t.build();
        CHECK(t.names() == "old,new");
        CHECK(t.out[1].state == LauncherNetState::WrongPassword);
        CHECK_FALSE(t.out[1].kept);
        // Back on another network the answer stays said, until it is asked for again.
        t.ask.poll(WifiLinkState::Up, "old", WifiFail::None, 9000);
        CHECK(std::string(t.ask.failed()) == "new");
        t.ask.ask("new", 10000);
        CHECK(std::string(t.ask.failed()).empty());
    }
    SECTION("another reason") {
        t.ask.poll(WifiLinkState::Failed, "new", WifiFail::NoNetwork, 4000);
        t.build();
        for (size_t i = 0; i < t.n; ++i)
            if (!strcmp(t.out[i].ssid, "new")) {
                CHECK(t.out[i].state == LauncherNetState::Failed);
                CHECK(std::string(t.out[i].why) == "network not found");
            }
    }
    SECTION("Wi-Fi switched off meanwhile") {
        t.ask.poll(WifiLinkState::Off, "", WifiFail::None, 4000);
        CHECK(std::string(t.ask.wanted()).empty());
        CHECK(std::string(t.ask.failed()).empty());
    }
}

TEST_CASE("a Failed from before is no answer, one that stays is") {
    NetAsk a;
    a.ask("new", 0xFFFFFF00u);   // the clock wraps meanwhile
    a.poll(WifiLinkState::Failed, "old", WifiFail::Timeout, 0xFFFFFF80u);
    CHECK(std::string(a.wanted()) == "new");
    a.poll(WifiLinkState::Failed, "old", WifiFail::NoMem, NetAsk::kRefusedMs);
    CHECK(std::string(a.wanted()).empty());
    CHECK(std::string(a.failed()) == "new");
    CHECK(a.why() == WifiFail::NoMem);
}

TEST_CASE("no answer at all ends too") {
    NetAsk a;
    a.ask("new", 0);
    a.poll(WifiLinkState::Up, "old", WifiFail::None, NetAsk::kGiveUpMs - 1);
    CHECK(std::string(a.wanted()) == "new");
    a.poll(WifiLinkState::Up, "old", WifiFail::None, NetAsk::kGiveUpMs);
    CHECK(std::string(a.failed()) == "new");
    CHECK(a.why() == WifiFail::Timeout);
}

TEST_CASE("a saved network the link gave up on by itself says why") {
    NetAsk a;
    a.poll(WifiLinkState::Failed, "home", WifiFail::Auth, 100);
    CHECK(std::string(a.failed()) == "home");
    a.poll(WifiLinkState::Up, "home", WifiFail::None, 200);
    CHECK(std::string(a.failed()).empty());
    a.poll(WifiLinkState::Failed, "home", WifiFail::Lost, 300);
    a.drop();
    CHECK(std::string(a.failed()).empty());
}

TEST_CASE("every reason fits the page") {
    for (int f = 0; f <= (int)WifiFail::NotNetworkMode; ++f) {
        const char* w = wifiFailWords((WifiFail)f);
        CHECK(strlen(w) > 0);
        CHECK(strlen(w) < sizeof(LauncherNet::why));
    }
}
