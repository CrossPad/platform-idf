#include <catch2/catch_test_macros.hpp>

#include "beatflow/Chop.hpp"
#include "beatflow/MasterBus.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace beatflow;

namespace {
constexpr uint32_t kBeat = 22050;   // 120 BPM

/// @p frames of a sine at @p amp through @p m, in the board's blocks; the peak and the RMS after the first quarter.
struct Heard { float peak = 0, rms = 0; };
Heard run(MasterBus& m, uint32_t frames, float amp, float hz = 220.0f, uint32_t* at = nullptr) {
    static uint32_t zero;
    if (!at) { zero = 0; at = &zero; }
    Heard h;
    double sum = 0;
    uint32_t n = 0;
    for (uint32_t done = 0; done < frames; done += 64) {
        float b[128];
        for (uint32_t i = 0; i < 64; ++i, ++*at) b[2 * i] = b[2 * i + 1] = amp * std::sin(6.2831853f * hz * (float)*at / 44100.0f);
        m.process(b, 64, kBeat, done);
        for (float x : b) {
            REQUIRE(std::isfinite(x));
            h.peak = std::max(h.peak, std::fabs(x));
            if (done > frames / 4) { sum += (double)x * x; ++n; }
        }
    }
    h.rms = n ? (float)std::sqrt(sum / n) : 0.0f;
    return h;
}
MasterSettings flat() {
    MasterSettings s;
    s.knob[kPress] = s.knob[kDrive] = 0;
    return s;
}
}

TEST_CASE("MasterBus: off and with nothing held it is a wire", "[beatflow]") {
    MasterBus m;
    const Heard h = run(m, 44100, 0.5f);
    CHECK(std::fabs(h.peak - 0.5f) < 0.001f);
    CHECK(std::fabs(m.takePeak() - 0.5f) < 0.001f);
}

TEST_CASE("MasterBus: flat knobs change nothing below the ceiling, the limiter holds above it", "[beatflow]") {
    MasterBus m;
    m.set(flat());
    CHECK(std::fabs(run(m, 44100, 0.5f).peak - 0.5f) < 0.01f);
    CHECK(run(m, 44100, 3.0f).peak <= 0.971f);
}

TEST_CASE("MasterBus: DOCISK brings a quiet beat up and never past the ceiling", "[beatflow]") {
    MasterBus a, b;
    a.set(flat());
    MasterSettings s = flat();
    s.knob[kPress] = 100;
    b.set(s);
    CHECK(run(b, 44100, 0.1f).rms > 1.3f * run(a, 44100, 0.1f).rms);
    CHECK(run(b, 44100, 0.9f).peak <= 0.971f);
    s.knob[kDrive] = s.knob[kLow] = s.knob[kHigh] = s.knob[kWidth] = s.knob[kLoud] = 100;
    b.set(s);
    CHECK(run(b, 44100, 1.0f, 60.0f).peak <= 0.971f);
}

TEST_CASE("MasterBus: every effect held stays in bounds and lets go again", "[beatflow]") {
    for (uint8_t fx = 0; fx < kMasterFxCount; ++fx) {
        MasterBus m;
        REQUIRE(m.enableFx());
        m.setAmount(100);
        uint32_t at = 0;
        run(m, 44100, 0.5f, 220.0f, &at);
        m.holdFx(fx, true);
        CHECK(run(m, 88200, 0.5f, 220.0f, &at).peak < 2.0f);
        m.holdFx(fx, false);
        if (fx == kFxEcho || fx == kFxDub) run(m, 10 * 44100, 0.0f, 220.0f, &at);   // what it rings on for
        else run(m, 11025, 0.5f, 220.0f, &at);
        const float after = run(m, 11008, 0.5f, 220.0f, &at).peak;
        INFO("fx " << (int)fx);
        CHECK(std::fabs(after - 0.5f) < 0.01f);
    }
}

TEST_CASE("MasterBus: CISZA is silent, TAPE STOP comes to rest, a stutter goes on without the beat", "[beatflow]") {
    MasterBus m;
    REQUIRE(m.enableFx());
    uint32_t at = 0;
    run(m, 44100, 0.5f, 220.0f, &at);
    m.holdFx(kFxCut, true);
    run(m, 4410, 0.5f, 220.0f, &at);
    CHECK(run(m, 4410, 0.5f, 220.0f, &at).peak < 0.001f);
    m.holdFx(kFxCut, false);
    run(m, 44100, 0.5f, 220.0f, &at);
    m.holdFx(kFxTapeStop, true);
    run(m, 44100, 0.5f, 220.0f, &at);
    CHECK(run(m, 4410, 0.5f, 220.0f, &at).peak < 0.001f);
    m.holdFx(kFxTapeStop, false);
    run(m, 44100, 0.5f, 220.0f, &at);
    m.holdFx(kFxStutter16, true);
    run(m, 4410, 0.0f, 220.0f, &at);
    CHECK(run(m, 44100, 0.0f, 220.0f, &at).rms > 0.2f);   // nothing comes in: what was heard repeats
}

TEST_CASE("trimTake: the silence round a hit goes, and it is as loud as it can be", "[beatflow]") {
    std::vector<int16_t> d(44100, 5);
    for (int i = 0; i < 4000; ++i) d[(size_t)(20000 + i)] = (int16_t)(6000 * std::sin(i * 0.1) * std::exp(-i / 900.0));
    SampleBuf b{d.data(), 44100, 1, 44100};
    trimTake(b);
    CHECK(b.frames < 7000);
    CHECK(b.frames > 2500);
    int peak = 0, first = 0;
    for (uint32_t i = 0; i < b.frames; ++i) peak = std::max(peak, std::abs((int)d[i]));
    while (std::abs((int)d[(size_t)first]) < peak / 20) ++first;
    CHECK(peak > 28000);
    CHECK(first < 200);
}
