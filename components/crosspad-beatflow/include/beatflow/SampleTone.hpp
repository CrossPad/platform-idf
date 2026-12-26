// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* SLICER's FX: a sound given another colour off the clock, from one file on
 * the card to another of the same length, so its cuts stay where they are.
 * Streamed in pieces -- a sample of minutes needs no more memory than a short one. */

#include "beatflow/BeatTypes.hpp"
#include "beatflow/CardSound.hpp"
#include "beatflow/Export.hpp"

#include <string>

namespace beatflow {

struct Peaks;

/// A knob's lowest, highest and a detent.
struct ToneRange { int8_t lo, hi, step; };
constexpr ToneRange kToneRange[kToneKnobs] = {{0, 100, 5}, {-100, 100, 5}, {0, 100, 5}, {0, 100, 5},
                                              {-12, 12, 1}, {-12, 12, 1}, {0, 100, 5}, {-12, 12, 1},
                                              {0, 100, 5}, {0, 100, 5}, {0, 100, 5}, {0, 100, 5}};

/// Channels of what @p t makes of @p f: what moves is stereo, of a mono sample too.
uint8_t toneChannels(const WavFile& f, const Tone& t);

/// Frames [start, end) of @p f through @p tone to a 16-bit WAV at @p path;
/// what sounds up to @p lead frames before them is in their echo, not in the
/// file.
/// @p peaks, when given, is the level of what was written.
/// @p step (percent) between pieces; false from it stops it.
bool renderTone(const WavFile& f, uint32_t start, uint32_t end, uint32_t lead, const Tone& tone, const char* path, const Allocator& mem,
                bool (*step)(void* ctx, uint8_t percent), void* ctx, Peaks* peaks, std::string* why);

/// Frames of a file that are in memory, as many channels as it has: not read from the card again.
struct ToneSource { const int16_t* pcm = nullptr; uint32_t first = 0, frames = 0; };
/// The same to a WAV in memory, @p bytes of it, the caller's to give back to @p mem; nullptr with @p why.
void* renderToneToMemory(const WavFile& f, uint32_t start, uint32_t end, uint32_t lead, const Tone& tone, const ToneSource& near, const Allocator& mem,
                         bool (*step)(void* ctx, uint8_t percent), void* ctx, uint32_t& bytes, std::string* why);

} // namespace beatflow
