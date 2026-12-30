// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace crosspad {

/* What the pad LEDs and the speaker amp may take while no charger feeds the
 * board: both run straight from +VSW. The display is not limited. */

/// WS2812B-2020: 12 mA per colour channel at full scale.
constexpr uint32_t kLedChannelMa = 12;
/// The pads together.
constexpr uint32_t kBatteryPadsMa = 300;
/// The speakers' highest level (0..100): two codec steps of ~1.5 dB under the
/// top, half the power into the amp.
constexpr uint8_t kBatterySpeakerMax = 94;

/// Scale (0..256) a frame of pad colours is shown at so that it stays inside
/// kBatteryPadsMa. @p channelSum: every colour channel of the frame, added up.
constexpr uint32_t batteryPadScale(uint32_t channelSum)
{
    constexpr uint32_t budget = kBatteryPadsMa * 255 / kLedChannelMa;
    return channelSum <= budget ? 256 : budget * 256 / channelSum;
}

constexpr uint8_t scaleChannel(uint8_t v, uint32_t scale) { return (uint8_t)(v * scale / 256); }

/// The level the speakers get out of the one the user keeps.
constexpr uint8_t speakerLevel(uint8_t kept, bool onBattery)
{
    return onBattery && kept > kBatterySpeakerMax ? kBatterySpeakerMax : kept;
}

} // namespace crosspad

/// The power source changed: the pads' and the speakers' limits follow.
/// Cheap when nothing changed.
void battery_limits_set(bool onBattery);
