// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* The SAMPLE tab's cuts: a sample in up to sixteen slices, a pad each, pad 1
 * the sample's start. Equal parts, or AUTO -- a cut at each of the strongest
 * attacks. Also the picture of the sample the tab draws. */

#include "beatflow/RamSampler.hpp"

#include <cstdint>
#include <vector>

namespace beatflow {

/// A sound's level along its length: the peak of every @c hop frames. What the
/// cuts and the picture are made of, so neither needs the sound in memory.
struct Peaks {
    uint32_t hop = 256, frames = 0, rate = 44100;
    std::vector<uint16_t> level;

    /// For @p n frames, 16 thousand levels at most.
    void begin(uint32_t n, uint32_t sampleRate, uint32_t finest = 256);
    /// The next @p n frames (whole hops, but for the last call).
    void add(const int16_t* pcm, uint32_t n, uint8_t channels);
};
Peaks peaksOf(const SampleBuf& buf);

enum class ChopMode : uint8_t { Equal16 = 0, Equal8, Auto, Hand, Count };

struct Slices {
    static constexpr int kMax = 16;
    uint32_t start[kMax] = {};
    uint8_t  count = 0;
    uint32_t end   = 0;   ///< the last slice's end: the sample's

    /// Slice @p i is [start[i], this).
    uint32_t endOf(int i) const { return i + 1 < count ? start[i + 1] : end; }
};

/// @p n equal slices of @p frames.
void chopEqual(uint32_t frames, uint8_t n, Slices& out);
/// A cut at each of the (up to 15) strongest attacks after the start.
void chopAuto(const Peaks& p, Slices& out);
/// Hand (cut on the pads while it plays) has no cuts of its own: as Equal16.
void chop(const Peaks& p, ChopMode mode, Slices& out);
/// A take for a pad: without the silence before and after it, its peak to -1 dB.
struct Trim { uint32_t start = 0, end = 0; float gain = 1.0f; };
Trim trimTake(const Peaks& p);
/// Moves slice @p i's start by @p delta frames, kept between its neighbours
/// (slice 0 included: the sample's start can move in too).
void moveCut(Slices& s, int i, int32_t delta);

/// The sample's level in @p n columns, 0..100 each.
void overview(const Peaks& p, uint8_t* cols, int n);

/// The slices as pads: pad i plays slice i, the pads past the last are empty.
void slicesToSet(const SampleBuf* buf, const Slices& s, SoundSet& out);

} // namespace beatflow
