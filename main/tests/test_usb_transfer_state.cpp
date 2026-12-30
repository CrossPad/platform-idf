// SPDX-License-Identifier: GPL-3.0-or-later
// The state line of the "SD card as USB drive" screen
// (main/include/usb_transfer_state.h): what each thing a host does leaves
// on it, an eject above all — "safe to exit" must not outlive the eject, and
// must not be ended by the reads a host makes of a drive it has just ejected.
#include <catch2/catch_test_macros.hpp>

#include "usb_transfer_state.h"

namespace {

constexpr int64_t kSecondUs = 1000 * 1000;
constexpr bool kCard = true;
constexpr bool kConfigured = true;

// A host that enumerated the drive, read its partition table and ejected it.
void enumerate_and_eject(UsbDriveActivity &a)
{
    a.onConfigured();
    a.onRead(8);
    a.onStartStop(/*start=*/false, /*loadEject=*/true);
    REQUIRE(a.state(kCard, kConfigured, 10 * kSecondUs) == USB_TRANSFER_EJECTED);
}

} // namespace

TEST_CASE("a drive nobody touched is waiting", "[usb_transfer]")
{
    UsbDriveActivity a;
    CHECK(a.state(kCard, !kConfigured, 0) == USB_TRANSFER_WAITING);
    // Configured alone is every host that only charges the board.
    a.onConfigured();
    CHECK(a.state(kCard, kConfigured, kSecondUs) == USB_TRANSFER_WAITING);
    // The first two seconds of a boot are not a write.
    CHECK(a.state(kCard, kConfigured, UsbDriveActivity::kBusyUs / 2) == USB_TRANSFER_WAITING);
}

TEST_CASE("no card wins over everything", "[usb_transfer]")
{
    UsbDriveActivity a;
    enumerate_and_eject(a);
    CHECK(a.state(!kCard, kConfigured, 10 * kSecondUs) == USB_TRANSFER_NO_CARD);
}

TEST_CASE("reads mount, a write is busy for two seconds", "[usb_transfer]")
{
    UsbDriveActivity a;
    a.onConfigured();
    a.onRead(8);
    CHECK(a.state(kCard, kConfigured, kSecondUs) == USB_TRANSFER_MOUNTED);
    CHECK(a.readSectors() == 8);

    a.onWrite(4, 5 * kSecondUs);
    CHECK(a.writeSectors() == 4);
    CHECK(a.state(kCard, kConfigured, 5 * kSecondUs + UsbDriveActivity::kBusyUs - 1) == USB_TRANSFER_BUSY);
    CHECK(a.state(kCard, kConfigured, 5 * kSecondUs + UsbDriveActivity::kBusyUs) == USB_TRANSFER_MOUNTED);
    // The cable out: nothing is open on a computer that is not there.
    CHECK(a.state(kCard, !kConfigured, 60 * kSecondUs) == USB_TRANSFER_WAITING);
}

TEST_CASE("an eject holds while the host stays away", "[usb_transfer]")
{
    UsbDriveActivity a;
    enumerate_and_eject(a);
    // "Safely remove" drops the configuration and powers the port off; pulling
    // the cable looks the same from here. Neither is the host coming back.
    CHECK(a.state(kCard, !kConfigured, 11 * kSecondUs) == USB_TRANSFER_EJECTED);
    CHECK(a.state(kCard, !kConfigured, 3600 * kSecondUs) == USB_TRANSFER_EJECTED);
    // A stop without the eject bit is a spin-down, and a second eject is one.
    a.onStartStop(false, false);
    a.onStartStop(false, true);
    CHECK(a.state(kCard, kConfigured, 12 * kSecondUs) == USB_TRANSFER_EJECTED);
}

TEST_CASE("an eject ends when the cable is plugged in again", "[usb_transfer]")
{
    UsbDriveActivity a;
    enumerate_and_eject(a);
    a.onConfigured();
    // The counters of the first session are still there, so this is "open on
    // the computer" before the host's first read of the second one.
    CHECK(a.state(kCard, kConfigured, 20 * kSecondUs) == USB_TRANSFER_MOUNTED);
}

TEST_CASE("an eject ends at START STOP UNIT with start set", "[usb_transfer]")
{
    SECTION("a plain start") {
        UsbDriveActivity a;
        enumerate_and_eject(a);
        a.onStartStop(true, false);
        CHECK(a.state(kCard, kConfigured, 20 * kSecondUs) == USB_TRANSFER_MOUNTED);
    }
    SECTION("a load") {
        UsbDriveActivity a;
        enumerate_and_eject(a);
        a.onStartStop(true, true);
        CHECK(a.state(kCard, kConfigured, 20 * kSecondUs) == USB_TRANSFER_MOUNTED);
    }
}

TEST_CASE("an ejected drive has no medium until the host is back", "[usb_transfer]")
{
    UsbDriveActivity a;
    CHECK(a.mediumPresent());
    a.onConfigured();
    a.onRead(8);
    // A spin-down leaves the card in.
    a.onStartStop(false, false);
    CHECK(a.mediumPresent());

    a.onStartStop(false, true);
    CHECK_FALSE(a.mediumPresent());
    // The caller refuses reads and writes on that answer; one that slipped
    // past it (a command already on its way) is counted and changes nothing.
    a.onRead(4);
    a.onWrite(4, 20 * kSecondUs);
    CHECK_FALSE(a.mediumPresent());
    CHECK(a.state(kCard, kConfigured, 20 * kSecondUs + 1) == USB_TRANSFER_EJECTED);

    a.onConfigured();
    CHECK(a.mediumPresent());
    CHECK(a.state(kCard, kConfigured, 20 * kSecondUs + 1) == USB_TRANSFER_BUSY);
}
