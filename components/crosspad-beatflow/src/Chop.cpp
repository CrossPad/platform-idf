// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/Chop.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace beatflow {

void Peaks::begin(uint32_t n, uint32_t sampleRate, uint32_t finest) {
    frames = n;
    rate = sampleRate;
    for (hop = finest; n / hop > 16384; hop *= 2) {}
    level.clear();
    level.reserve(n / hop + 1);
}

void Peaks::add(const int16_t* pcm, uint32_t n, uint8_t channels) {
    const uint32_t ch = channels == 2 ? 2 : 1;
    for (uint32_t f = 0; f < n; f += hop) {
        int peak = 0;
        for (uint32_t i = f * ch, e = std::min(f + hop, n) * ch; i < e; ++i) peak = std::max(peak, std::abs((int)pcm[i]));
        level.push_back((uint16_t)peak);
    }
}

Peaks peaksOf(const SampleBuf& buf) {
    Peaks p;
    p.begin(buf.frames, buf.rate);
    p.add(buf.data, buf.frames, buf.channels);
    return p;
}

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
void chopAuto(const Peaks& p, Slices& out) {
    const uint32_t hops = (uint32_t)p.level.size();
    if (hops < 4) {
        chopEqual(p.frames, 16, out);
        return;
    }
    std::vector<float> rise(hops, 0.0f);
    float prev = 0.0f;
    for (uint32_t h = 0; h < hops; ++h) {
        const float lvl = std::log1p((float)p.level[h]);
        rise[h] = std::max(0.0f, lvl - prev);
        prev = lvl;
    }
    const uint32_t gap = std::max<uint32_t>(hops / 32, (uint32_t)(0.05f * (float)p.rate / (float)p.hop) + 1);
    std::vector<uint32_t> cuts;
    cuts.push_back(0);
    std::vector<uint16_t> order(hops);
    for (uint32_t h = 0; h < hops; ++h) order[h] = (uint16_t)h;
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
    out.end = p.frames;
    out.count = (uint8_t)cuts.size();
    for (size_t i = 0; i < cuts.size(); ++i) out.start[i] = cuts[i] * p.hop;
}

void chop(const Peaks& p, ChopMode mode, Slices& out) {
    switch (mode) {
        case ChopMode::Equal8: chopEqual(p.frames, 8, out); break;
        case ChopMode::Auto:   chopAuto(p, out); break;
        default:               chopEqual(p.frames, 16, out); break;
    }
}

void moveCut(Slices& s, int i, int32_t delta) {
    if (i < 0 || i >= s.count) return;
    const int64_t lo = i > 0 ? (int64_t)s.start[i - 1] + 64 : 0;
    const int64_t hi = (int64_t)s.endOf(i) - 64;
    if (hi < lo) return;
    s.start[i] = (uint32_t)std::clamp<int64_t>((int64_t)s.start[i] + delta, lo, hi);
}

void overview(const Peaks& p, uint8_t* cols, int n) {
    const uint32_t hops = (uint32_t)p.level.size();
    for (int c = 0; c < n; ++c) {
        const uint32_t a = (uint32_t)((uint64_t)hops * c / n), b = std::max(a + 1, (uint32_t)((uint64_t)hops * (c + 1) / n));
        uint32_t peak = 0;
        for (uint32_t h = a; h < std::min(b, hops); ++h) peak = std::max<uint32_t>(peak, p.level[h]);
        cols[c] = (uint8_t)(peak * 100 / 32768);
    }
}

Trim trimTake(const Peaks& p) {
    Trim t;
    t.end = p.frames;
    int peak = 0;
    for (uint16_t l : p.level) peak = std::max<int>(peak, l);
    if (peak < 200) return t;   // nothing but noise: as it is
    size_t a = 0, b = p.level.size();
    while (a < b && p.level[a] < peak / 25) ++a;
    while (b > a && p.level[b - 1] < peak / 100) --b;
    const uint32_t lead = p.rate / 330, rest = p.rate / 40, from = (uint32_t)a * p.hop;   // 3 ms, 25 ms
    t.start = from > lead ? from - lead : 0;
    t.end = std::min(p.frames, (uint32_t)b * p.hop + rest);
    t.gain = 29200.0f / (float)peak;
    return t;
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
