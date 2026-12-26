// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/Space.hpp"

#include <algorithm>
#include <cmath>
#include <new>

namespace beatflow {

namespace {
// Frames at any rate: prime to each other, all longer than a step.
constexpr uint32_t kPre = 881, kDiff[] = {142, 277, 379}, kLen[] = {1433, 1601, 1867, 2053, 2251, 2399, 2617, 2797};
constexpr uint32_t kFloats = kPre + 142 + 277 + 379 + 1433 + 1601 + 1867 + 2053 + 2251 + 2399 + 2617 + 2797;

/// The next @p n places of a line, in the one or two runs its end cuts them into.
template <class L, class F> void along(L& l, uint32_t n, F&& run) {
    for (uint32_t from = 0; from < n;) {
        const uint32_t m = std::min(n - from, l.len - l.pos);
        run(l.at + l.pos, from, m);
        from += m;
        l.pos = l.pos + m == l.len ? 0 : l.pos + m;
    }
}
} // namespace

Space::~Space() { delete[] mem_; }

bool Space::enable() {
    if (mem_) return true;
    mem_ = new (std::nothrow) float[kFloats]();
    if (!mem_) return false;
    float* at = mem_;
    auto take = [&at](Line& l, uint32_t len) {
        l.at = at;
        l.len = len;
        at += len;
    };
    take(pre_, kPre);
    for (int k = 0; k < kDiffusers; ++k) take(diff_[k], kDiff[k]);
    for (int k = 0; k < kLines; ++k) take(line_[k], kLen[k]);
    return true;
}

void Space::process(float* io, uint32_t frames, uint8_t size, const float* send) {
    if (!mem_) return;
    if (size && size != size_) {        // at 0 the tail rings out as it was
        size_ = size;
        const float k = (float)size / 100.0f, seconds = 0.7f + 3.3f * k * k;
        for (int i = 0; i < kLines; ++i) gain_[i] = std::pow(10.0f, -3.0f * (float)kLen[i] / (seconds * (float)rate_));
        cut_ = 1.0f - std::exp(-6.2831853f * 6500.0f / (float)rate_);
    }
    for (uint32_t at = 0; at < frames; at += kStep) block(io + 2 * (size_t)at, std::min(kStep, frames - at), send + at);
}

void Space::block(float* io, uint32_t n, const float* send) {
    float loudest = 0;
    for (uint32_t i = 0; i < n; ++i) {
        in_[i] = (io[2 * i] + io[2 * i + 1]) * 0.35f * send[i];
        loudest = std::max(loudest, std::fabs(in_[i]));
    }
    if (loudest > 1e-5f) ringing_ = (uint32_t)(5.0f * (float)rate_);
    else if (ringing_ <= n) {
        if (ringing_) std::fill(mem_, mem_ + kFloats, 0.0f);
        ringing_ = 0;
        std::fill(low_, low_ + kLines, 0.0f);
        return;
    } else ringing_ -= n;

    along(pre_, n, [this](float* at, uint32_t from, uint32_t m) { std::swap_ranges(at, at + m, in_ + from); });
    for (Line& l : diff_)
        along(l, n, [this](float* at, uint32_t from, uint32_t m) {
            for (uint32_t i = 0; i < m; ++i) {
                const float was = at[i], x = in_[from + i] - 0.62f * was;
                at[i] = x;
                in_[from + i] = was + 0.62f * x;
            }
        });
    for (int k = 0; k < kLines; ++k) {
        float low = low_[k];
        const float g = gain_[k], cut = cut_;
        uint32_t pos = line_[k].pos;                  // read here, written below
        for (uint32_t i = 0; i < n; ++i) {
            low += (line_[k].at[pos] - low) * cut;
            mix_[k][i] = low * g;
            if (++pos == line_[k].len) pos = 0;
        }
        low_[k] = std::fabs(low) > 1e-9f ? low : 0.0f;
    }
    // Out: the lines with one sign or the other, so the sides have nothing in common.
    for (uint32_t i = 0; i < n; ++i) {
        const float a = mix_[0][i] + mix_[3][i] - mix_[5][i], b = mix_[2][i] - mix_[4][i] + mix_[7][i];
        const float c = mix_[1][i] - mix_[6][i];
        io[2 * i] += a + b + c;
        io[2 * i + 1] += a - b - c;
    }
    // Every line hears all the others (Hadamard), nothing lost and nothing gained.
    for (int half = 1; half < kLines; half *= 2)
        for (int p = 0; p < kLines; ++p) {
            if (p & half) continue;
            float *x = mix_[p], *y = mix_[p + half];
            for (uint32_t i = 0; i < n; ++i) {
                const float u = x[i], v = y[i];
                x[i] = u + v;
                y[i] = u - v;
            }
        }
    for (int p = 0; p < kLines; ++p) {
        const float sign = p & 1 ? -1.0f : 1.0f;
        along(line_[p], n, [&](float* at, uint32_t from, uint32_t m) {
            for (uint32_t i = 0; i < m; ++i) at[i] = mix_[p][from + i] * 0.35355339f + sign * in_[from + i];
        });
    }
}

} // namespace beatflow
