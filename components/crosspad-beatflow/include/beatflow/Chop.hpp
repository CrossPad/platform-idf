// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* The SAMPLE tab's cuts: a sample in up to sixteen slices, a pad each, pad 1
 * the sample's start. Equal parts, or AUTO -- a cut at each of the strongest
 * attacks. Also the picture of the sample the tab draws. */

#include "beatflow/RamSampler.hpp"

#include <cstdint>

namespace beatflow {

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
void chopAuto(const SampleBuf& buf, Slices& out);
/// Hand (cut on the pads while it plays) has no cuts of its own: as Equal16.
void chop(const SampleBuf& buf, ChopMode mode, Slices& out);
/// A take for a pad: the silence before and after it goes, its peak to -1 dB.
void trimTake(SampleBuf& buf);
/// Moves slice @p i's start by @p delta frames, kept between its neighbours
/// (slice 0 included: the sample's start can move in too).
void moveCut(Slices& s, int i, int32_t delta);

/// The sample's level in @p n columns, 0..100 each.
void overview(const SampleBuf& buf, uint8_t* cols, int n);

/// The slices as pads: pad i plays slice i, the pads past the last are empty.
void slicesToSet(const SampleBuf* buf, const Slices& s, SoundSet& out);

} // namespace beatflow
