// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A take from the built-in mics made fit to use, off the clock: the two mics
 * as one (they hear the same, their noise is not the same), the rumble under
 * 60 Hz cut, the room's steady noise taken down by its own spectrum, the
 * level brought up. The noise is learned from the take's quietest moments; a
 * take without any is cleaned of what an earlier one taught (MicRoom). */

#include "beatflow/CardSound.hpp"

#include "crosspad/dsp/IFft.hpp"

#include <functional>

namespace beatflow {

struct MicCleaned {
    bool  mono = false;       ///< the two mics were one sound
    bool  denoised = false;   ///< the noise was known, and taken down
    bool  remembered = false; ///< known from an earlier take, this one had no quiet
    float noiseDb = -120.0f;  ///< that moment's level, before anything was done, dBFS
    float gain = 1.0f;        ///< what the level was brought up by
    bool  clipped = false;    ///< the take itself hit full scale: the input's gain is too high
};

/// Memory for the work (45 kB, in one piece).
struct MicMemory {
    void* (*alloc)(size_t) = nullptr;
    void (*free)(void*) = nullptr;
};

/// The mics' noise as the last take with a quiet moment had it, for those without one.
struct MicRoom {
    static constexpr uint32_t kBins = 513;
    struct Noise {
        bool  known = false;
        float mean[kBins], top[kBins];      ///< power a bin: on average, at most
        void  scale(float by) {
            for (uint32_t k = 0; known && k < kBins; ++k) {
                mean[k] *= by;
                top[k] *= by;
            }
        }
    } one, two;                             ///< the two mics as one, and as two
};

/// @p in cleaned to a 16-bit WAV of the same length at @p path. @p progress: 0..100.
bool cleanMicTake(const WavFile& in, const char* path, crosspad::IFft& fft, const MicMemory& mem, MicRoom& room, MicCleaned& out,
                  const std::function<void(int)>& progress = {});

} // namespace beatflow
