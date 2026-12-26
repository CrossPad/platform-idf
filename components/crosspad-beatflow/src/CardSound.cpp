// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/CardSound.hpp"

#include "beatflow/BeatFile.hpp"

#include "crosspad/platform/IFileSystem.hpp"
#include "crosspad/platform/PlatformServices.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

namespace beatflow {

namespace {
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

struct MemoryFile { char path[24] = {}; uint8_t* data = nullptr; uint32_t bytes = 0; void (*free)(void*) = nullptr; };
MemoryFile s_files[8];
std::mutex s_filesLock;          // the streaming task reads while the loader drops another
} // namespace

bool addMemoryFile(const char* path, void* data, uint32_t bytes, void (*free)(void*)) {
    std::lock_guard<std::mutex> hold(s_filesLock);
    for (MemoryFile& f : s_files) {
        if (f.data || std::strlen(path) >= sizeof f.path) continue;
        std::strcpy(f.path, path);
        f.data = static_cast<uint8_t*>(data);
        f.bytes = bytes;
        f.free = free;
        return true;
    }
    return false;
}

void dropMemoryFile(const char* path) {
    std::lock_guard<std::mutex> hold(s_filesLock);
    for (MemoryFile& f : s_files) {
        if (!f.data || std::strcmp(f.path, path)) continue;
        f.free(f.data);
        f = MemoryFile{};
    }
}

uint32_t readFileAt(const char* path, uint32_t offset, void* dst, uint32_t bytes) {
    if (inMemory(path)) {
        std::lock_guard<std::mutex> hold(s_filesLock);
        for (const MemoryFile& f : s_files) {
            if (!f.data || std::strcmp(f.path, path) || offset >= f.bytes) continue;
            bytes = std::min(bytes, f.bytes - offset);
            std::memcpy(dst, f.data + offset, bytes);
            return bytes;
        }
        return 0;
    }
    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    const int fd = fs.openRead(path);
    if (fd < 0) return 0;
    uint32_t got = 0;
    if (fs.seek(fd, offset)) {
        while (got < bytes) {
            // In pieces: between them the card is a streaming voice's.
            const long n = fs.read(fd, static_cast<uint8_t*>(dst) + got, std::min<uint32_t>(bytes - got, 16384));
            if (n <= 0) break;
            got += (uint32_t)n;
        }
    }
    fs.close(fd);
    return got;
}

bool openWav(const std::string& path, WavFile& out, std::string* why) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    out = WavFile{};
    if (path.size() >= sizeof out.path) return fail("the path is too long");
    uint8_t hdr[12];
    if (readFileAt(path.c_str(), 0, hdr, 12) != 12) return fail("cannot open the file");
    if (std::memcmp(hdr, "RIFF", 4) || std::memcmp(hdr + 8, "WAVE", 4)) return fail("not a WAV file");
    uint16_t fmt = 0;
    uint32_t at = 12;
    for (int guard = 0; guard < 64 && !out.dataAt; ++guard) {
        uint8_t ck[24];
        const uint32_t got = readFileAt(path.c_str(), at, ck, sizeof ck);
        if (got < 8) break;
        const uint32_t size = le32(ck + 4);
        if (!std::memcmp(ck, "fmt ", 4)) {
            if (size < 16 || got < 24) return fail("broken WAV header");
            fmt = le16(ck + 8);
            out.channels = (uint8_t)std::min<uint16_t>(le16(ck + 10), 255);
            out.rate = le32(ck + 12);
            out.bits = (uint8_t)std::min<uint16_t>(le16(ck + 22), 255);
        } else if (!std::memcmp(ck, "data", 4)) {
            out.dataAt = at + 8;
            if (out.channels && out.bits >= 8) out.frames = size / (out.channels * (out.bits / 8u));
        }
        at += 8 + size + (size & 1);
    }
    if (!out.dataAt || !out.channels || !out.rate) return fail("no sound in the file");
    if ((fmt != 1 && fmt != 0xFFFE) || (out.bits != 16 && out.bits != 24) || out.channels > 2)
        return fail("only WAV, 16 or 24 bit, mono or stereo");
    /* A data chunk stated past the end of the file ends where the file does. */
    crosspad::FileStat st;
    if (!inMemory(path.c_str()) && crosspad::getFileSystem().stat(path.c_str(), &st) == crosspad::FsStat::Found && st.size > out.dataAt)
        out.frames = (uint32_t)std::min<uint64_t>(out.frames, (st.size - out.dataAt) / (out.channels * (out.bits / 8u)));
    if (!out.frames) return fail("an empty file");
    std::memcpy(out.path, path.c_str(), path.size() + 1);
    return true;
}

uint32_t readFrames(const WavFile& f, CardRead read, uint32_t first, uint32_t frames, int16_t* dst) {
    if (first >= f.frames) return 0;
    frames = std::min(frames, f.frames - first);
    const uint32_t ch = f.channels;
    if (f.bits == 16) return read(f.path, f.dataAt + first * ch * 2, dst, frames * ch * 2) / (ch * 2);
    /* 24 bit: as many as fit raw into what is left of dst, narrowed where
     * they lie; two thirds of the rest each time, the last few by themselves. */
    uint32_t done = 0;
    while (done < frames) {
        int16_t* to = dst + (size_t)done * ch;
        uint8_t few[96];
        uint32_t n = (frames - done) * 2 / 3;
        uint8_t* raw = reinterpret_cast<uint8_t*>(to);
        if (n < 16) {
            n = std::min<uint32_t>(frames - done, 16);
            raw = few;
        }
        const uint32_t got = read(f.path, f.dataAt + (first + done) * ch * 3, raw, n * ch * 3) / (ch * 3);
        for (uint32_t k = 0; k < got * ch; ++k) to[k] = (int16_t)(raw[3 * k + 1] | raw[3 * k + 2] << 8);
        done += got;
        if (got < n) break;
    }
    return done;
}

bool copyWav(const WavFile& f, uint32_t start, uint32_t end, float gain, uint32_t rate, const char* path) {
    constexpr uint32_t kPiece = 4096;    // frames
    end = std::min(end ? end : f.frames, f.frames);
    std::unique_ptr<int16_t[]> piece(new (std::nothrow) int16_t[kPiece * 2]);
    if (start >= end || !piece) return false;
    std::FILE* out = std::fopen(path, "wb");
    if (!out) return false;
    uint8_t h[44];
    wavHeader(h, f.channels, rate, end - start);
    bool ok = std::fwrite(h, 1, sizeof h, out) == sizeof h;
    const uint32_t fade = std::min<uint32_t>((end - start) / 4, 256);   // where it was cut off
    for (uint32_t at = start; ok && at < end;) {
        const uint32_t n = std::min(kPiece, end - at);
        ok = readFrames(f, readFileAt, at, n, piece.get()) == n;
        if (gain != 1.0f || end < f.frames) {
            for (uint32_t i = 0; i < n; ++i) {
                const float g = gain * (end - at - i < fade ? (float)(end - at - i) / (float)fade : 1.0f);
                for (uint32_t c = 0; c < f.channels; ++c) {
                    int16_t& s = piece[i * f.channels + c];
                    s = (int16_t)std::clamp((float)s * g, -32768.0f, 32767.0f);
                }
            }
        }
        ok = ok && std::fwrite(piece.get(), f.channels * 2u, n, out) == n;
        at += n;
    }
    return std::fclose(out) == 0 && ok;
}

bool renderWav(const WavFile& f, uint32_t start, uint32_t end, const crosspad::SampleFx& fx, const char* path, void (*breathe)()) {
    constexpr uint32_t kPiece = 4096;    // frames
    end = std::min(end ? end : f.frames, f.frames);
    std::unique_ptr<int16_t[]> piece(new (std::nothrow) int16_t[kPiece * 2]);
    if (start >= end || !piece) return false;
    std::FILE* out = std::fopen(path, "wb");
    if (!out) return false;
    const uint32_t total = end - start, ch = f.channels;
    uint8_t h[44];
    wavHeader(h, ch, f.rate, total);
    bool ok = std::fwrite(h, 1, sizeof h, out) == sizeof h;
    crosspad::SampleFilters filters;
    filters.set(fx, f.rate);
    const bool cut = fx.reverse ? start > 0 : end < f.frames;
    const uint32_t fade = cut ? std::min<uint32_t>(total / 4, 256) : 0;
    for (uint32_t at = 0; ok && at < total;) {
        const uint32_t n = std::min(kPiece, total - at);
        int16_t* d = piece.get();
        ok = readFrames(f, readFileAt, fx.reverse ? end - at - n : start + at, n, d) == n;
        if (!ok) break;
        if (ch == 1)                          // the filters take two channels
            for (uint32_t i = n; i-- > 0;) d[i * 2] = d[i * 2 + 1] = d[i];
        if (fx.reverse)
            for (uint32_t i = 0; i < n / 2; ++i)
                for (uint32_t c = 0; c < 2; ++c) std::swap(d[i * 2 + c], d[(n - 1 - i) * 2 + c]);
        filters.process(d, n);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t left = total - at - i;
            if (left >= fade) continue;
            for (uint32_t c = 0; c < 2; ++c) d[i * 2 + c] = (int16_t)((int32_t)d[i * 2 + c] * (int32_t)left / (int32_t)fade);
        }
        if (ch == 1)
            for (uint32_t i = 0; i < n; ++i) d[i] = d[i * 2];
        ok = std::fwrite(d, ch * 2u, n, out) == n;
        at += n;
        if (breathe) breathe();
    }
    return std::fclose(out) == 0 && ok;
}

} // namespace beatflow
