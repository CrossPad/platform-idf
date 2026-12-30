// SPDX-License-Identifier: GPL-3.0-or-later
// The battery limits: every frame of pad colours stays inside its current,
// the frames that already do are left alone, and only a loud speaker is cut.
#include <catch2/catch_test_macros.hpp>

#include "BatteryLimits.hpp"

using namespace crosspad;

namespace {
uint32_t frameMa(uint8_t channel, uint32_t channels, uint32_t scale)
{
    return scaleChannel(channel, scale) * channels * kLedChannelMa / 255;
}
} // namespace

TEST_CASE("a frame of pads never takes more than its battery budget")
{
    for (uint32_t channels = 1; channels <= 48; ++channels)
        for (uint32_t v = 0; v <= 255; ++v)
            REQUIRE(frameMa((uint8_t)v, channels, batteryPadScale(v * channels)) <= kBatteryPadsMa);
}

TEST_CASE("full white is dimmed to about half, not to black")
{
    const uint8_t v = scaleChannel(255, batteryPadScale(48 * 255));
    REQUIRE(v >= 125);
    REQUIRE(v <= 133);
}

TEST_CASE("frames inside the budget are shown as they are")
{
    REQUIRE(batteryPadScale(0) == 256);
    REQUIRE(batteryPadScale(48 * 100) == 256);   // all white at the default brightness
    REQUIRE(batteryPadScale(16 * 255) == 256);   // all pads one full primary
    REQUIRE(scaleChannel(255, 256) == 255);
    REQUIRE(scaleChannel(1, 256) == 1);
}

TEST_CASE("the speakers are limited only on battery and only at the top")
{
    REQUIRE(speakerLevel(100, true) == kBatterySpeakerMax);
    REQUIRE(speakerLevel(100, false) == 100);
    REQUIRE(speakerLevel(64, true) == 64);
    REQUIRE(speakerLevel(0, true) == 0);
}
