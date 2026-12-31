// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The files an instrument is saved with: every zone's sample copied into the
// instrument's own folder, never over a file that is there and differs.
// Free of ESP includes for main/tests/test_instrument_files.cpp.

#include "crosspad/kit/KitInfo.hpp"
#include "crosspad/kit/KitPathUtils.hpp"
#include "crosspad/platform/IFileSystem.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>

namespace instrument_files {

/// Copies a file, both named on the mount; false leaves no half of it.
using CopyFn = bool (*)(const std::string& from, const std::string& to);

/// Both read whole, and the same byte for byte.
inline bool same_file(const std::string& a, const std::string& b)
{
    constexpr size_t kChunk = 2048;
    std::unique_ptr<char[]> buf(new (std::nothrow) char[2 * kChunk]);
    if (!buf) return false;
    std::FILE* fa = std::fopen(a.c_str(), "rb");
    std::FILE* fb = fa ? std::fopen(b.c_str(), "rb") : nullptr;
    bool same = fb != nullptr;
    while (same) {
        const size_t na = std::fread(buf.get(), 1, kChunk, fa);
        const size_t nb = std::fread(buf.get() + kChunk, 1, kChunk, fb);
        same = na == nb && std::memcmp(buf.get(), buf.get() + kChunk, na) == 0;
        if (na < kChunk) break;
    }
    same = same && !std::ferror(fa) && !std::ferror(fb);
    if (fa) std::fclose(fa);
    if (fb) std::fclose(fb);
    return same;
}

/// @p from in @p samplesDir, under its own name or the first with a number
/// before it that is free. A copy made by an earlier save is used again.
/// Returns the name, "" when it could not be copied.
inline std::string keep_sample(const std::string& from, const std::string& samplesDir, CopyFn copy)
{
    const std::string own = from.substr(from.rfind('/') + 1);
    for (int n = 1; n < 100; ++n) {
        const std::string name = n == 1 ? own : std::to_string(n) + "_" + own;
        const std::string to = samplesDir + "/" + name;
        /* Another zone of this instrument may play the file that is there, or
         * the instrument this one replaces. One the card does not answer for
         * is there as well. */
        if (crosspad::getFileSystem().stat(to.c_str(), nullptr) == crosspad::FsStat::Missing)
            return copy(from, to) ? name : std::string();
        if (same_file(from, to)) return name;
    }
    return {};
}

/// Every zone of @p spec onto a file inside its folder, named relative to it.
/// Every sample inside the instrument: a take the Recorder reuses or a file
/// someone deletes must not take a zone with it. Returns the sample that could
/// not be kept, "" when all are.
inline std::string keep_samples(crosspad::KitInfo& spec, const std::string& mount, CopyFn copy)
{
    const std::string dir = spec.path.substr(0, spec.path.rfind('/'));
    for (auto& z : spec.instrument.zones) {
        const std::string from = crosspad::resolveKitSamplePath(spec.path, z.sample);
        if (from.compare(0, dir.size() + 1, dir + "/") == 0) {
            z.sample = from.substr(dir.size() + 1);
            continue;
        }
        const std::string name = keep_sample(mount + from, mount + dir + "/SAMPLES", copy);
        if (name.empty()) return from.substr(from.rfind('/') + 1);
        z.sample = "SAMPLES/" + name;
    }
    return {};
}

} // namespace instrument_files
