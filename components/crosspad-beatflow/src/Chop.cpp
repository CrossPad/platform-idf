// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/Chop.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace beatflow {

namespace {
constexpr uint32_t kHop = 256;   // frames a level of the attack finder

/// The louder channel's peak of frame range [a, b).
int peakOf(const SampleBuf& buf, uint32_t a, uint32_t b) {
    const uint8_t ch = buf.channels == 2 ? 2 : 1;
    int peak = 0;
    for (uint32_t i = a * ch; i < b * ch; ++i) peak = std::max(peak, std::abs((int)buf.data[i]));
    return peak;
}
} // namespace

void chopEqual(uint32_t frames, uint8_t n, Slices& out) {
    out = Slices{};
    n = (uint8_t)std::clamp<int>(n, 1, Slices::kMax);
    out.count = n;
    out.end = frames;
    for (uint8_t i = 0; i < n; ++i) out.start[i] = (uint32_t)((uint64_t)frames * i / n);
}

/* An attack is where the level jumps: the rise of each hop's log level over
 * the one before. The strongest rises, at least a 32nd of the sample (and
 * 50 ms) apart, are the cuts; the sample's start is always the first. */
void chopAuto(const SampleBuf& buf, Slices& out) {
    if (!buf.data || buf.frames < kHop * 4) {
        chopEqual(buf.frames, 16, out);
        return;
    }
    const uint32_t hops = buf.frames / kHop;
    std::vector<float> rise(hops, 0.0f);
    float prev = 0.0f;
    for (uint32_t h = 0; h < hops; ++h) {
        const float lvl = std::log1p((float)peakOf(buf, h * kHop, (h + 1) * kHop));
        rise[h] = std::max(0.0f, lvl - prev);
        prev = lvl;
    }
    const uint32_t gap = std::max<uint32_t>(hops / 32, (uint32_t)(0.05f * (float)buf.rate / kHop) + 1);
    std::vector<uint32_t> cuts;
    cuts.push_back(0);
    std::vector<uint32_t> order(hops);
    for (uint32_t h = 0; h < hops; ++h) order[h] = h;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return rise[a] > rise[b]; });
    const float floor = rise[order[0]] * 0.15f;
    for (uint32_t h : order) {
        if ((int)cuts.size() >= Slices::kMax || rise[h] <= floor) break;
        bool clear = true;
        for (uint32_t c : cuts)
            if ((h > c ? h - c : c - h) < gap) { clear = false; break; }
        if (clear) cuts.push_back(h);
    }
    std::sort(cuts.begin(), cuts.end());
    out = Slices{};
    out.end = buf.frames;
    out.count = (uint8_t)cuts.size();
    for (size_t i = 0; i < cuts.size(); ++i) out.start[i] = cuts[i] * kHop;
}

void chop(const SampleBuf& buf, ChopMode mode, Slices& out) {
    switch (mode) {
        case ChopMode::Equal8: chopEqual(buf.frames, 8, out); break;
        case ChopMode::Auto:   chopAuto(buf, out); break;
        default:               chopEqual(buf.frames, 16, out); break;
    }
}

void moveCut(Slices& s, int i, int32_t delta) {
    if (i < 0 || i >= s.count) return;
    const int64_t lo = i > 0 ? (int64_t)s.start[i - 1] + 64 : 0;
    const int64_t hi = (int64_t)s.endOf(i) - 64;
    if (hi < lo) return;
    s.start[i] = (uint32_t)std::clamp<int64_t>((int64_t)s.start[i] + delta, lo, hi);
}

void overview(const SampleBuf& buf, uint8_t* cols, int n) {
    if (!buf.data || !buf.frames || n <= 0) {
        for (int i = 0; i < n; ++i) cols[i] = 0;
        return;
    }
    for (int c = 0; c < n; ++c) {
        const uint32_t a = (uint32_t)((uint64_t)buf.frames * c / n);
        const uint32_t b = std::max(a + 1, (uint32_t)((uint64_t)buf.frames * (c + 1) / n));
        cols[c] = (uint8_t)(peakOf(buf, a, std::min(b, buf.frames)) * 100 / 32768);
    }
}

void trimTake(SampleBuf& buf) {
    const uint32_t ch = buf.channels == 2 ? 2 : 1;
    auto level = [&](uint32_t f) {
        int v = std::abs((int)buf.data[f * ch]);
        return ch == 2 ? std::max(v, std::abs((int)buf.data[f * ch + 1])) : v;
    };
    int peak = 0;
    for (uint32_t f = 0; f < buf.frames; ++f) peak = std::max(peak, level(f));
    if (peak < 200) return;   // nothing but noise: as it is
    const uint32_t lead = buf.rate / 330, rest = buf.rate / 40;   // 3 ms, 25 ms
    uint32_t a = 0, b = buf.frames;
    while (a < b && level(a) < peak / 25) ++a;
    while (b > a && level(b - 1) < peak / 100) --b;
    a = a > lead ? a - lead : 0;
    b = std::min(buf.frames, b + rest);
    const float g = 29200.0f / (float)peak;
    const uint32_t n = b - a, in = std::min<uint32_t>(n / 4, 32), out = std::min<uint32_t>(n / 4, rest / 2);
    for (uint32_t f = 0; f < n; ++f) {
        float e = g;
        if (f < in) e *= (float)f / (float)in;
        if (n - f <= out) e *= (float)(n - f) / (float)out;
        for (uint32_t c = 0; c < ch; ++c) buf.data[f * ch + c] = (int16_t)((float)buf.data[(a + f) * ch + c] * e);
    }
    buf.frames = n;
}

void slicesToSet(const SampleBuf* buf, const Slices& s, SoundSet& out) {
    out = SoundSet{};
    out.whole.buf = buf;
    out.whole.choke = 1;
    for (int i = 0; i < s.count && i < SoundSet::kSounds; ++i) {
        Sound& p = out.pad[i];
        p.buf = buf;
        p.start = s.start[i];
        p.end = s.endOf(i);
        p.choke = 1;   // one slice at a time, as a chopped loop is played
    }
}

} // namespace beatflow
