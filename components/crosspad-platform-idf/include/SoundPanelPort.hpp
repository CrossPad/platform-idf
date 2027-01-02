// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "InputPairPort.hpp"

#include <cstdint>

class AudioMixerEngine;

namespace crosspad {

class AppSoundBus;

/// The sound panel (ISoundPanel) over the mixer. @p chMarker is a channel of
/// the board's own engines that always exists: its USB send says whether the
/// app goes to the host. After every channel is added.
void sound_panel_init(AudioMixerEngine& mixer, const uint8_t (&chIn)[kInputSources], uint8_t chUsb, uint8_t chMarker);

/// An IN channel a take of the panel records: its ADC is held on it.
bool sound_panel_wants_input(int src);
/// Every tenth of a second, from the input monitor's job: the end of a take.
void sound_panel_poll();

/// RT: whether the app's sound goes to the host.
bool sound_panel_app_to_host();
/// RT: the panel's sources are listened to instead of the pads' tap.
bool sound_panel_rt_wants_mix();
/// RT, after the mixer's render: the sources summed into @p out. False while
/// the take waits for its first sound: this block is not for the recorder.
bool sound_panel_rt_mix(AudioMixerEngine& mixer, const AppSoundBus& app, float* out, uint32_t frames);

} // namespace crosspad
