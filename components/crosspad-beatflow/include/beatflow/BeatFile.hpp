// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A beat on the card (BEATFLOW.md, section 2): /sdcard/BEATS/<NAME>/
 *   beat.json   the settings, the sequences' names and lengths, the chain,
 *               which kit and instruments, the sample's cuts
 *   seq.bin     every sequence's events, binary
 *   sample.wav  the sample, as it was in RAM
 *   sample_fx_<hash>.wav  the same through SLICER's FX, one for each setting of
 *               the knobs the sequences have (before 0.9.9 sample_fx.wav, the one)
 *   pad_NN.wav  a drum pad recorded or picked over the kit's
 * Read only when a beat is opened, written only when it is saved. */

#include "beatflow/BeatEngine.hpp"
#include "beatflow/Chop.hpp"
#include "beatflow/MasterBus.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace beatflow {

constexpr int kPitchOctMax = 4;

/// What a beat holds beside its events.
struct BeatMeta {
    std::string name;
    std::string kit;           ///< the drums' kit.json (logical path)
    std::string bass;          ///< the 808's instrument (logical path)
    std::string pitch;         ///< PITCH's instrument (logical path)
    bool        hasSample = false;
    std::string sampleFrom;    ///< what the sample is called on screen
    ChopMode    chopMode  = ChopMode::Equal16;
    Slices      slices;
    Scale       scale     = Scale::Minor;
    uint8_t     root      = 36;     ///< pad 1's note on 808: C1
    uint8_t     pitchOct  = 2;      ///< PITCH's pad 1 is this many octaves above it: C3, in the same scale
    uint8_t     level[kTracks] = {80, 80, 80, 80};   ///< percent
    std::vector<SeqSound> sound = std::vector<SeqSound>(kSeqs);
    bool        spaceIn = false;   ///< read from a beat of before 0.9.7: its sample_fx.wav has SPACE in it
    /// Pads with a sound of their own over the kit's: pad_NN.wav in the beat's folder.
    uint16_t    ownPads = 0;
    std::string padName[kPads];
    MasterSettings master;
};

std::string beatJson(const BeatData& beat, const BeatMeta& meta);
/// False (and @p why) on text that is not a beat; @p beat keeps its events.
bool parseBeatJson(const std::string& text, BeatData& beat, BeatMeta& meta, std::string* why = nullptr);

bool writeSeqBin(std::FILE* f, const BeatData& beat);
/// Only the events: names and lengths come from beat.json.
bool readSeqBin(std::FILE* f, BeatData& beat);

/// The 44 bytes before the samples of a 16-bit PCM WAV.
void wavHeader(uint8_t* h, uint32_t channels, uint32_t rate, uint32_t frames);
/// A 16-bit PCM WAV of @p buf.
bool writeWav(const char* path, const SampleBuf& buf);

/// A beat's folder name from what the user typed: upper case, A-Z 0-9 _ -.
std::string beatFolderName(const std::string& name);

} // namespace beatflow
