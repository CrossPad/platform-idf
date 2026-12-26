#include <catch2/catch_test_macros.hpp>

#include "beatflow/Space.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace beatflow;

namespace {
constexpr uint32_t kRate = 44100;

/// 0.2 s of a tone, then silence: what the reverb adds.
std::vector<float> ring(uint8_t knob, uint32_t frames, uint32_t block = 256) {
    Space s;
    REQUIRE(s.enable());
    s.setRate(kRate);
    std::vector<float> io(2 * (size_t)frames), dry;
    for (uint32_t i = 0; i < kRate / 5; ++i) io[2 * i] = io[2 * i + 1] = 0.4f * std::sin(0.06f * (float)i) * std::sin(0.0021f * (float)i);
    dry = io;
    const std::vector<float> send(block, Space::sendOf(knob));
    for (uint32_t at = 0; at < frames; at += block) s.process(&io[2 * (size_t)at], std::min(block, frames - at), knob, send.data());
    for (size_t i = 0; i < io.size(); ++i) io[i] -= dry[i];
    return io;
}
double level(const std::vector<float>& d, double from, double to) {
    double e = 0;
    size_t n = 0;
    for (size_t i = 2 * (size_t)(from * kRate); i < 2 * (size_t)(to * kRate) && i < d.size(); ++i, ++n) e += d[i] * d[i];
    return std::sqrt(e / (double)n);
}
}

TEST_CASE("Space: it rings on after the sound, the longer and louder the further it is turned", "[beatflow]") {
    const double dry = 0.4 / 2;
    double before = 0, late = 0;
    for (int knob : {15, 40, 70, 100}) {
        const auto d = ring((uint8_t)knob, 4 * kRate);
        const double now = level(d, 0.05, 0.2), after = level(d, 0.25, 0.4), end = level(d, 1.2, 1.4);
        std::printf("SPACE %3d: during %.3f  just after %.3f  a second later %.4f  (dry %.2f)\n", knob, now, after, end, dry);
        CHECK(after > before);
        CHECK(end > late);
        before = after;
        late = end;
        float top = 0;
        for (float x : d) top = std::max(top, std::fabs(x));
        CHECK(top < 1.5f);
    }
    CHECK(before > dry * 0.3);
}

TEST_CASE("Space: wide, the same in any block, and silent in the end", "[beatflow]") {
    const auto a = ring(60, kRate), b = ring(60, kRate, 64);
    double off = 0, sides = 0, all = 0;
    for (size_t i = 0; i < a.size(); i += 2) {
        off = std::max<double>(off, std::fabs(a[i] - b[i]));
        sides += std::pow(a[i] - a[i + 1], 2);
        all += std::pow(a[i] + a[i + 1], 2);
    }
    CHECK(off < 1e-5);
    CHECK(sides > all * 0.4);
    CHECK(sides < all * 2.5);

    Space s;
    CHECK(!s.active(50));                          // no memory yet
    REQUIRE(s.enable());
    CHECK(s.active(50));
    CHECK(!s.active(0));
    std::vector<float> io(512, 0.3f);
    const std::vector<float> send(256, Space::sendOf(100)), none(256, 0.0f);
    s.process(io.data(), 256, 100, send.data());
    CHECK(s.active(0));                            // turned off, it rings out
    uint32_t blocks = 0;
    for (; s.active(0) && blocks < 2000; ++blocks) {
        std::fill(io.begin(), io.end(), 0.0f);
        s.process(io.data(), 256, 0, none.data());
    }
    CHECK(blocks < 6 * kRate / 256);
    CHECK(std::fabs(io[510]) < 0.001f);
}
