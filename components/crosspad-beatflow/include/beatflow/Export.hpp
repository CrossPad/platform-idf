// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* MIX → EXPORT: the beat to a WAV on the card, rendered off the clock by an
 * engine and a sampler of its own over the same sounds -- the chain when
 * there is one, else the sequence on screen once -- with a second of tail. */

#include "beatflow/BeatEngine.hpp"
#include "beatflow/BeatPlayer.hpp"
#include "beatflow/MasterBus.hpp"
#include "beatflow/StudioSampler.hpp"

#include <string>

namespace beatflow {

struct Allocator {
    void* (*alloc)(size_t bytes) = nullptr;
    void  (*free)(void* p)       = nullptr;
};

struct ExportJob {
    const BeatData* beat = nullptr;
    const TrackSounds* sounds[kTracks] = {};
    float    level[kTracks] = {0.8f, 0.8f, 0.8f, 0.8f};   ///< 0 for a track muted (or left out by a solo)
    struct Look {
        int8_t  eq[kTracks][kEqBands] = {};               ///< the export's; a freeze is before the equalizer
        PadMix  pads[kPads];
        uint8_t space[BeatPlayer::kSends] = {};           ///< SLICER's SPACE, what each slice sends; a freeze of its track has it in it
    } look[kSeqs];                                        ///< a sequence each
    MasterSettings master;
    uint32_t rate  = 44100;
    uint8_t  seq   = 0;      ///< played when the chain is empty
    crosspad::BlockPool* pool = nullptr;   ///< for the sounds longer than their heads
    void (*growPool)(uint32_t blocks) = nullptr;
};

/// Frames the export writes.
uint32_t exportFrames(const ExportJob& job);

/// @p progress (percent) after each piece; false from it stops the export.
using ExportProgress = bool (*)(void* ctx, uint8_t percent);
bool exportBeat(const ExportJob& job, const char* path, ExportProgress progress, void* ctx, std::string* why);

/// MIX → FREEZE: @p track of sequence @p seq as one loop of audio at unity
/// -- its second pass, so what rings over the loop's end is in its start.
/// The memory comes from @p mem; free @p out.pcm with it.
bool renderFreeze(const ExportJob& job, uint8_t track, FrozenAudio& out, const Allocator& mem, std::string* why);

} // namespace beatflow
