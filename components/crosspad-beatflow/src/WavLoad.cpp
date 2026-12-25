// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/WavLoad.hpp"

#include "crosspad/platform/IFileSystem.hpp"

#include <algorithm>
#include <cstring>

namespace beatflow {

namespace {
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

struct Fd {
    crosspad::IFileSystem& fs;
    int fd;
    ~Fd() { if (fd >= 0) fs.close(fd); }
};

bool readAll(crosspad::IFileSystem& fs, int fd, void* dst, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    while (n) {
        const long got = fs.read(fd, d, n);
        if (got <= 0) return false;
        d += got;
        n -= (size_t)got;
    }
    return true;
}
} // namespace

bool loadWav(crosspad::IFileSystem& fs, const std::string& path, SampleBuf& out, const Allocator& mem,
             uint32_t maxFrames, std::string* why) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    if (!mem.alloc || !mem.free) return fail("no memory to load into");
    Fd f{fs, fs.openRead(path.c_str())};
    if (f.fd < 0) return fail("cannot open the file");
    uint8_t hdr[12];
    if (!readAll(fs, f.fd, hdr, 12) || std::memcmp(hdr, "RIFF", 4) || std::memcmp(hdr + 8, "WAVE", 4))
        return fail("not a WAV");
    uint16_t fmt = 0, channels = 0, bits = 0;
    uint32_t rate = 0, dataAt = 0, dataBytes = 0, at = 12;
    for (int guard = 0; guard < 64 && !dataAt; ++guard) {
        uint8_t ck[8];
        if (!fs.seek(f.fd, at) || !readAll(fs, f.fd, ck, 8)) break;
        const uint32_t size = le32(ck + 4);
        if (!std::memcmp(ck, "fmt ", 4)) {
            uint8_t b[16];
            if (size < 16 || !readAll(fs, f.fd, b, 16)) return fail("a broken fmt chunk");
            fmt = le16(b);
            channels = le16(b + 2);
            rate = le32(b + 4);
            bits = le16(b + 14);
        } else if (!std::memcmp(ck, "data", 4)) {
            dataAt = at + 8;
            dataBytes = size;
        }
        at += 8 + size + (size & 1);
    }
    if (!dataAt || !channels) return fail("no audio in the file");
    if ((fmt != 1 && fmt != 0xFFFE) || (bits != 16 && bits != 24) || channels > 2)
        return fail("only 16 or 24-bit PCM, mono or stereo");
    const uint32_t frameBytes = channels * (bits / 8);
    uint32_t frames = dataBytes / frameBytes;
    if (maxFrames && frames > maxFrames) frames = maxFrames;
    if (!frames) return fail("an empty file");
    auto* data = static_cast<int16_t*>(mem.alloc((size_t)frames * channels * sizeof(int16_t)));
    if (!data) return fail("not enough memory for the sample");
    if (!fs.seek(f.fd, dataAt)) { mem.free(data); return fail("cannot read the file"); }
    /* In pieces: 24-bit frames are read raw and narrowed in place. */
    uint8_t piece[4096];
    const uint32_t perPiece = sizeof(piece) / frameBytes;
    for (uint32_t done = 0; done < frames;) {
        const uint32_t n = std::min(perPiece, frames - done);
        if (!readAll(fs, f.fd, piece, (size_t)n * frameBytes)) { mem.free(data); return fail("cannot read the file"); }
        int16_t* dst = data + (size_t)done * channels;
        if (bits == 16) {
            std::memcpy(dst, piece, (size_t)n * frameBytes);
        } else {
            for (uint32_t k = 0; k < n * channels; ++k) dst[k] = (int16_t)(piece[3 * k + 1] | piece[3 * k + 2] << 8);
        }
        done += n;
    }
    out.data = data;
    out.frames = frames;
    out.channels = (uint8_t)channels;
    out.rate = rate;
    return true;
}

void freeWav(SampleBuf& buf, const Allocator& mem) {
    if (buf.data && mem.free) mem.free(buf.data);
    buf = SampleBuf{};
}

} // namespace beatflow
