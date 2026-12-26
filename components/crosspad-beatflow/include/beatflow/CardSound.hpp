// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A sound on the card, of any length: its header, its frames as 16 bit, and
 * a part of it copied to a file of its own. */

#include <crosspad/sampletools/SampleFx.hpp>

#include <cstdint>
#include <string>

namespace beatflow {

/// A sound's file on the card (openWav()).
struct WavFile {
    char     path[200] = {};
    uint32_t dataAt = 0, frames = 0, rate = 0;
    uint8_t  channels = 0, bits = 0;
};

/// A sound in memory, whole: interleaved 16-bit frames.
struct SampleBuf {
    int16_t* data     = nullptr;
    uint32_t frames   = 0;
    uint8_t  channels = 1;
    uint32_t rate     = 44100;
};

/// Bytes [offset, offset + bytes) of a file; how many there were.
using CardRead = uint32_t (*)(const char* path, uint32_t offset, void* dst, uint32_t bytes);
/// The portable one: open, seek, read, close; a file in memory too.
uint32_t readFileAt(const char* path, uint32_t offset, void* dst, uint32_t bytes);

/* A file in memory, read by its name as one on the card is: a render to be
 * heard once needs no card. Its bytes are given back when it is dropped, by
 * whoever has seen to it that nothing plays it. */
constexpr char kMemoryFile[] = "ram:";
inline bool inMemory(const char* path) { return path[0] == 'r' && path[1] == 'a' && path[2] == 'm' && path[3] == ':'; }
/// False with nothing taken when there are too many.
bool addMemoryFile(const char* path, void* data, uint32_t bytes, void (*free)(void*));
void dropMemoryFile(const char* path);

/// PCM, 16 or 24 bit, mono or stereo; false with @p why on anything else.
bool openWav(const std::string& path, WavFile& out, std::string* why = nullptr);
/// Frames [first, first + frames) into @p dst as interleaved 16 bit; how many there were.
uint32_t readFrames(const WavFile& f, CardRead read, uint32_t first, uint32_t frames, int16_t* dst);

/// Frames [start, end) of @p f at @p gain to a 16-bit WAV at @p path, its rate written as @p rate.
bool copyWav(const WavFile& f, uint32_t start, uint32_t end, float gain, uint32_t rate, const char* path);
/// Frames [start, end) as @p fx has them, backwards first, then filtered, to a
/// 16-bit WAV; @p breathe is called between pieces.
bool renderWav(const WavFile& f, uint32_t start, uint32_t end, const crosspad::SampleFx& fx, const char* path, void (*breathe)() = nullptr);

} // namespace beatflow
