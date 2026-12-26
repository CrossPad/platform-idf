// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A kit.json, a take and a cut sample made into the pads Studio's sampler
 * engine plays, by the firmware's own rules (SamplerEnginePort.cpp,
 * build_pad()): layers by velocity or in turn, choke groups, attack, the
 * pad's and the kit's pitch in real time, the copies rendered for filters and
 * reverse, the drum synthesizer. The loader's side: it reads the card. */

#include "beatflow/BeatTypes.hpp"
#include "beatflow/CardSound.hpp"
#include "beatflow/Chop.hpp"

#include <crosspad/sampler/KitTake.hpp>
#include <crosspad/sampler/SampleStore.hpp>

#include <mutex>
#include <string>
#include <vector>

namespace beatflow {

/// The card for a store and its voices: the headers it has seen are kept, so a
/// refill goes straight to its frames.
class CardSource : public crosspad::ISampleSource {
public:
    explicit CardSource(CardRead read = readFileAt) : read_(read) {}
    void setRead(CardRead read) { read_ = read; }
    bool describe(const char* path, crosspad::SampleDesc& out) override;
    uint32_t read(const char* path, uint32_t first, uint32_t frames, int16_t* dst) override;
    /// @p path is played as if recorded at @p rate (a Slicer kit's PITCH), 0: as it was.
    void setRate(const char* path, uint32_t rate);
    /// Every header under @p dir let go of: files there are about to change.
    void forget(const std::string& dir);

private:
    static constexpr size_t kMost = 160;
    bool find(const char* path, WavFile& f);
    CardRead read_;
    std::mutex lock_;
    std::vector<WavFile> seen_;
    size_t oldest_ = 0;
    std::string ratePath_;
    uint32_t rate_ = 0;
};

/// Bytes the head of each sample of @p spec gets, all of them within @p budget.
uint32_t planHeads(CardSource& src, const crosspad::TakeSpec& spec, uint32_t budget);
/// Pad @p p of @p spec with its heads in @p store; the layers that are there
/// (1 for a pad of the drum synthesizer). A hit of a pattern has no length, so
/// a Hold or a Loop pad plays its sample once.
uint16_t buildPad(crosspad::SampleStore& store, CardSource& src, const crosspad::TakeSpec& spec, uint8_t p, uint32_t headBytes,
                  crosspad::KitPad& out);
/// Frames [start, end) of a file as a pad; false when there is no memory for its head.
bool filePad(crosspad::SampleStore& store, CardSource& src, const char* path, uint32_t start, uint32_t end, uint32_t headBytes,
             crosspad::KitPad& out);
/// A pad a slice, one sounding at a time; how many have their sound.
int slicePads(crosspad::SampleStore& store, CardSource& src, const char* path, const Slices& s, uint32_t budget, crosspad::KitPad out[kPads]);

} // namespace beatflow
