// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A sound on the card, of any length: its header, its frames as 16-bit, and
 * the ring a voice reads it through once it outruns what is held in memory.
 *
 * As in the sampler's engine: every sound keeps its first frames in RAM (a
 * SampleBuf over the file), so a hit never waits for the card, and what comes
 * after them is streamed -- through the engine's own BlockPool and
 * StreamWindow (crosspad-core), filled by the task that calls
 * RamSampler::serviceStreams(). */

#include "beatflow/RamSampler.hpp"

#include <crosspad/sampler/ISampleSource.hpp>

#include <cstdint>
#include <string>

namespace beatflow {

/// Bytes [offset, offset + bytes) of a file; how many there were.
using CardRead = uint32_t (*)(const char* path, uint32_t offset, void* dst, uint32_t bytes);
/// The portable one: open, seek, read, close.
uint32_t readFileAt(const char* path, uint32_t offset, void* dst, uint32_t bytes);

/// PCM, 16 or 24 bit, mono or stereo; false with @p why on anything else.
bool openWav(const std::string& path, WavFile& out, std::string* why = nullptr);
/// Frames [first, first + frames) into @p dst as interleaved 16 bit; how many there were.
uint32_t readFrames(const WavFile& f, CardRead read, uint32_t first, uint32_t frames, int16_t* dst);

/// One file for StreamWindow, which asks by path: there is only this one.
class WavSource : public crosspad::ISampleSource {
public:
    WavSource(const WavFile& f, CardRead read) : f_(f), read_(read) {}
    bool describe(const char*, crosspad::SampleDesc&) override { return false; }
    uint32_t read(const char*, uint32_t first, uint32_t frames, int16_t* dst) override { return readFrames(f_, read_, first, frames, dst); }

private:
    const WavFile& f_;
    CardRead read_;
};

/// Frames [start, end) of @p f at @p gain to a 16-bit WAV at @p path, its rate written as @p rate.
bool copyWav(const WavFile& f, uint32_t start, uint32_t end, float gain, uint32_t rate, const char* path);

} // namespace beatflow
