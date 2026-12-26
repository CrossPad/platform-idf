// The WiFi link's control task (components/crosspad-net/wifi_link.cpp) over a
// fake driver, timers and queue (fakes_net/), on one thread: nothing happens
// until pump() runs the task or advance() moves the clock.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "crosspad/net/WifiTypes.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "crosspad/status/CrosspadStatus.hpp"
#include "esp_wifi.h"   // the driver's reason codes
#include "fake_net.hpp"
#include "net_host.h"
#include "wifi_link.h"

using crosspad::WifiFail;
using crosspad::WifiLinkState;
namespace net = fake_net;

namespace {

constexpr uint64_t kLingerMs = 30000;
constexpr uint64_t kLongMs = 10 * 60 * 1000;

WifiLinkState state() { return static_cast<WifiLinkState>(wifi_link_state()); }
WifiFail failure() { return static_cast<WifiFail>(wifi_link_fail()); }

/* WiFi enabled, one saved network, the link torn down after the test. */
struct Board {
    Board() {
        crosspad::CrosspadSettings::getInstance()->wireless.enableWiFi = true;
        net::saved.clear();
        net::saved.put("home", "homepassword");
        net::credWrites = 0;
        net::puts.clear();
        net::calls.clear();
    }
    ~Board() {
        while (wifi_link_leases()) wifi_link_release();
        wifi_link_disconnect();
        net::advance(kLongMs);
    }
};

void connectUp() {
    net::pump();
    net::driverGotIp();
    net::pump();
    REQUIRE(state() == WifiLinkState::Up);
}

/* Up with nobody holding a lease: the linger is armed. */
void upWithoutLease() {
    wifi_link_connect_now();
    connectUp();
    REQUIRE(wifi_link_leases() == 0);
}

/* The radio is down, the driver and netif given back, BLE too. */
void requireRadioOff() {
    CHECK_FALSE(net::radioOn());
    CHECK_FALSE(net::driverInited());
    CHECK(net::count("netif_new") == net::count("netif_destroy"));
    CHECK(net::bleHeld == net::bleReleased);
    CHECK_FALSE(net_host.status->wifiConnected);
    uint32_t ip = 1;
    CHECK_FALSE(wifi_link_info(nullptr, 0, nullptr, &ip));
    CHECK(ip == 0);
}

void requireOff() {
    CHECK(state() == WifiLinkState::Off);
    CHECK(net_host.status->wifiState == static_cast<uint8_t>(WifiLinkState::Off));
    CHECK(failure() == WifiFail::None);
    requireRadioOff();
}

/* Nothing comes back by itself: no start, no connect. */
void requireStaysQuiet() {
    const int starts = net::count("wifi_start");
    const int connects = net::count("wifi_connect");
    net::advance(kLongMs);
    CHECK(net::count("wifi_start") == starts);
    CHECK(net::count("wifi_connect") == connects);
    requireOff();
}

void failEveryNetwork() {
    net::driverDisconnected(WIFI_REASON_NO_AP_FOUND);
    net::pump();
    REQUIRE(state() == WifiLinkState::Failed);
    REQUIRE(failure() == WifiFail::NoNetwork);
}

}  // namespace

TEST_CASE("disconnect while up with no lease stops the radio at once and retires the task", "[wifi]") {
    Board board;
    upWithoutLease();
    const int writes = net::credWrites;
    const uint64_t before = net::nowMs();

    wifi_link_disconnect();
    net::pump();

    CHECK(net::nowMs() == before);
    CHECK(net::count("wifi_stop") == 1);
    CHECK(net::count("wifi_deinit") == 1);
    requireOff();
    CHECK(net::count("task_delete") == 1);
    CHECK_FALSE(net::taskAlive());
    CHECK(net::credWrites == writes);
    CHECK(net::saved.size() == 1);
    CHECK(wifi_link_radio_idle());
    requireStaysQuiet();
}

TEST_CASE("the linger alone stops the radio only after 30 s", "[wifi]") {
    Board board;
    REQUIRE(wifi_link_acquire("test"));
    connectUp();
    wifi_link_release();
    net::pump();

    net::advance(kLingerMs - 1);
    CHECK(net::count("wifi_stop") == 0);
    CHECK(state() == WifiLinkState::Up);
    CHECK(net::radioOn());

    net::advance(1);
    CHECK(net::count("wifi_stop") == 1);
    CHECK(net::count("wifi_deinit") == 1);
    requireOff();
    CHECK_FALSE(net::taskAlive());
}

TEST_CASE("disconnect while connecting gives Off and no further attempt", "[wifi]") {
    Board board;
    net::saved.put("office", "officepassword");   // a next network to (not) try
    wifi_link_connect_now();
    net::pump();
    REQUIRE(state() == WifiLinkState::Connecting);
    REQUIRE(net::count("wifi_connect") == 1);

    wifi_link_disconnect();
    net::pump();

    requireOff();
    CHECK_FALSE(net::taskAlive());
    CHECK(net::count("wifi_connect") == 1);
    requireStaysQuiet();
}

TEST_CASE("disconnect while a lost link waits for its retry gives Off", "[wifi]") {
    Board board;
    REQUIRE(wifi_link_acquire("test"));
    connectUp();
    net::driverDisconnected(WIFI_REASON_BEACON_TIMEOUT);
    net::pump();
    REQUIRE(state() == WifiLinkState::Connecting);

    wifi_link_disconnect();
    net::pump();
    requireOff();
    requireStaysQuiet();
}

TEST_CASE("disconnect with a lease held keeps the count, and the next lease connects again", "[wifi]") {
    Board board;
    REQUIRE(wifi_link_acquire("holder"));
    connectUp();

    wifi_link_disconnect();
    net::pump();

    requireOff();
    CHECK(wifi_link_leases() == 1);
    CHECK(net::taskAlive());
    requireStaysQuiet();

    REQUIRE(wifi_link_acquire("next"));
    CHECK(wifi_link_leases() == 2);
    net::pump();
    CHECK(net::radioOn());
    CHECK(net::count("wifi_start") == 2);
    CHECK(net::count("wifi_connect") == 2);
    CHECK(net::connectingTo() == "home");
    connectUp();
}

TEST_CASE("disconnect with the radio off and no task does nothing", "[wifi]") {
    Board board;
    net::advance(kLongMs);
    REQUIRE_FALSE(net::taskAlive());
    const uint8_t before = wifi_link_state();
    net::calls.clear();

    wifi_link_disconnect();
    net::advance(kLongMs);

    CHECK(net::calls.empty());
    CHECK_FALSE(net::taskAlive());
    CHECK(net::queued() == 0);
    CHECK(wifi_link_state() == before);
}

TEST_CASE("disconnect after a failed connect gives Off while the task is still there", "[wifi]") {
    Board board;
    SECTION("with a lease held") {
        REQUIRE(wifi_link_acquire("test"));
        net::pump();
        failEveryNetwork();
        wifi_link_disconnect();
        net::pump();
        requireOff();
        CHECK(wifi_link_leases() == 1);
    }
    SECTION("within the linger of a connect nobody holds") {
        wifi_link_connect_now();
        net::pump();
        failEveryNetwork();
        REQUIRE(net::taskAlive());
        wifi_link_disconnect();
        net::pump();
        requireOff();
        CHECK_FALSE(net::taskAlive());
    }
}

TEST_CASE("disconnect after the task has retired leaves the failure as it was", "[wifi]") {
    Board board;
    wifi_link_connect_now();
    net::pump();
    failEveryNetwork();
    net::advance(kLingerMs);
    REQUIRE_FALSE(net::taskAlive());

    wifi_link_disconnect();
    net::pump();
    CHECK(state() == WifiLinkState::Failed);
    CHECK(failure() == WifiFail::NoNetwork);
}

TEST_CASE("an event that arrives late, after a disconnect, changes nothing", "[wifi]") {
    Board board;
    REQUIRE(wifi_link_acquire("holder"));   // the task stays to receive the events
    net::pump();
    const bool up = GENERATE(false, true);
    if (up) connectUp();
    const int writes = net::credWrites;

    SECTION("handled after the disconnect") {
        wifi_link_disconnect();
        net::pump();
        net::driverGotIp();
        net::driverDisconnected(WIFI_REASON_BEACON_TIMEOUT);
        net::pump();
    }
    SECTION("queued behind the disconnect") {
        wifi_link_disconnect();
        net::driverGotIp();
        net::driverDisconnected(WIFI_REASON_AUTH_FAIL);
        net::pump();
    }

    requireOff();
    CHECK(net::credWrites == writes);
    requireStaysQuiet();
}

TEST_CASE("an IP queued behind the disconnect of the last user changes nothing", "[wifi]") {
    Board board;
    wifi_link_connect_now();
    net::pump();
    wifi_link_disconnect();
    net::driverGotIp();
    net::pump();
    requireOff();
    CHECK(net::credWrites == 0);
    CHECK_FALSE(net::taskAlive());
    requireStaysQuiet();
}

TEST_CASE("an acquire queued right behind a disconnect is served", "[wifi]") {
    Board board;
    upWithoutLease();
    wifi_link_disconnect();
    REQUIRE(wifi_link_acquire("next"));
    net::pump();

    CHECK(net::count("wifi_stop") == 1);
    CHECK(net::radioOn());
    CHECK(net::count("wifi_connect") == 2);
    CHECK(net::taskAlive());
    connectUp();
    net::advance(kLongMs);
    CHECK(state() == WifiLinkState::Up);   // a lease is held: no linger
}

TEST_CASE("a connect-now or a pick queued right behind a disconnect is served", "[wifi]") {
    Board board;
    upWithoutLease();
    wifi_link_disconnect();
    const bool pick = GENERATE(false, true);
    if (pick) wifi_link_connect_candidate("cafe", "cafepassword");
    else wifi_link_connect_now();
    net::pump();

    CHECK(net::radioOn());
    CHECK(net::count("wifi_connect") == 2);
    CHECK(net::connectingTo() == (pick ? "cafe" : "home"));
    CHECK(net::taskAlive());
}

TEST_CASE("a scan queued right behind a disconnect is served", "[wifi]") {
    Board board;
    upWithoutLease();
    wifi_link_disconnect();
    wifi_ap_t found[WIFI_LINK_SCAN_MAX];
    CHECK(wifi_link_scan(found, WIFI_LINK_SCAN_MAX) == 1);
    CHECK(std::string(found[0].ssid) == "neighbour");
    CHECK(net::count("wifi_stop") == 1);
    CHECK(net::count("wifi_scan") == 1);
    CHECK(wifi_link_leases() == 0);
}

TEST_CASE("a picked network's password is not saved once disconnected", "[wifi]") {
    Board board;
    SECTION("disconnect while it connects") {
        wifi_link_connect_candidate("cafe", "cafepassword");
        net::pump();
        REQUIRE(net::connectingTo() == "cafe");
        wifi_link_disconnect();
        net::driverGotIp();
        net::pump();
    }
    SECTION("disconnect before the task has seen the pick") {
        wifi_link_connect_candidate("cafe", "cafepassword");
        wifi_link_disconnect();
        net::pump();
        net::driverGotIp();
        net::pump();
    }
    CHECK(net::puts.empty());
    CHECK(net::saved.find("cafe") < 0);
    requireOff();

    // The next connect goes to the saved network, and its success saves nothing of the pick.
    REQUIRE(wifi_link_acquire("next"));
    net::pump();
    CHECK(net::connectingTo() == "home");
    connectUp();
    CHECK(net::puts.empty());
    CHECK(net::saved.find("cafe") < 0);
}

TEST_CASE("a picked network that gets an IP is saved", "[wifi]") {
    Board board;
    wifi_link_connect_candidate("cafe", "cafepassword");
    connectUp();
    CHECK(net::puts == std::vector<std::string>{"cafe/cafepassword"});
}
