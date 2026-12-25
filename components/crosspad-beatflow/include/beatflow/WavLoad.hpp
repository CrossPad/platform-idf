// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A WAV whole into memory for RamSampler: PCM 16 or 24 bit, mono or stereo,
 * kept as interleaved 16-bit frames. The memory comes from the caller (the
 * board's PSRAM), so this is portable. */

#include "beatflow/RamSampler.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace crosspad { class IFileSystem; }

namespace beatflow {

struct Allocator {
    void* (*alloc)(size_t bytes) = nullptr;
    void  (*free)(void* p)       = nullptr;
};

/// Reads @p path into @p out (frames up to @p maxFrames, 0: all). False with
/// @p why on a file that is not one this can play or memory it cannot have.
bool loadWav(crosspad::IFileSystem& fs, const std::string& path, SampleBuf& out, const Allocator& mem,
             uint32_t maxFrames = 0, std::string* why = nullptr);
void freeWav(SampleBuf& buf, const Allocator& mem);

} // namespace beatflow
