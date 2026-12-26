#include <catch2/catch_test_macros.hpp>

#include "beatflow/BeatFile.hpp"
#include "beatflow/Chop.hpp"
#include "beatflow/SampleTone.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace beatflow;

namespace {
constexpr uint32_t kRate = 44100, kFrames = 44100;
int g_held = 0;
const Allocator kMem{[](size_t n) { ++g_held; return std::malloc(n); }, [](void* p) { if (p) --g_held; std::free(p); }};

std::string tmpPath(const char* name) {
    const char* dir = std::getenv("TMPDIR");
    return std::string(dir ? dir : "/tmp") + "/" + name;
}

/// Four hits a second of @p hz, dying away.
WavFile source(uint8_t channels, float hz = 441.0f, float level = 0.6f) {
    std::vector<int16_t> d(kFrames * channels);
    for (uint32_t i = 0; i < kFrames; ++i)
        for (uint8_t c = 0; c < channels; ++c)
            d[i * channels + c] = (int16_t)(32767 * level * std::sin(6.2831853f * hz * (float)i / kRate) * std::exp(-(float)(i % 11025) / 4000.0f));
    SampleBuf b;
    b.data = d.data();
    b.frames = kFrames;
    b.channels = channels;
    const std::string path = tmpPath(channels == 1 ? "bf_tone_mono.wav" : "bf_tone_stereo.wav");
    REQUIRE(writeWav(path.c_str(), b));
    WavFile f;
    REQUIRE(openWav(path, f));
    return f;
}

std::vector<int16_t> render(const WavFile& f, const Tone& t, uint32_t start = 0, uint32_t end = kFrames, uint32_t lead = 0, Peaks* peaks = nullptr) {
    const std::string to = tmpPath("bf_tone_out.wav");
    std::string why;
    REQUIRE(renderTone(f, start, end, lead, t, to.c_str(), kMem, nullptr, nullptr, peaks, &why));
    CHECK(g_held == 0);
    WavFile o;
    REQUIRE(openWav(to, o));
    REQUIRE(o.frames == end - start);
    REQUIRE(o.rate == f.rate);
    REQUIRE(o.channels == toneChannels(f, t));
    std::vector<int16_t> d((size_t)o.frames * o.channels);
    REQUIRE(readFrames(o, readFileAt, 0, o.frames, d.data()) == o.frames);
    return d;
}
Tone knob(ToneKnob k, int v) { Tone t; t.v[k] = (int8_t)v; return t; }
double rms(const std::vector<int16_t>& d) {
    double e = 0;
    for (int16_t x : d) e += (double)x * x;
    return std::sqrt(e / (double)d.size());
}
int crossings(const std::vector<int16_t>& d, size_t from, size_t to) {
    int n = 0;
    for (size_t i = from + 1; i < to; ++i) n += (d[i - 1] < 0) != (d[i] < 0);
    return n;
}
}

TEST_CASE("SampleTone: with nothing turned it is the sample", "[beatflow]") {
    for (uint8_t ch : {1, 2}) {
        const WavFile f = source(ch);
        std::vector<int16_t> in((size_t)kFrames * ch);
        REQUIRE(readFrames(f, readFileAt, 0, kFrames, in.data()) == kFrames);
        const auto out = render(f, Tone{});
        CHECK(in == out);
    }
}

TEST_CASE("SampleTone: every knob, at both ends, changes the sound and keeps its length and level", "[beatflow]") {
    for (uint8_t ch : {1, 2}) {
        const WavFile f = source(ch);
        const auto dry = render(f, Tone{});
        for (int k = 0; k < kToneKnobs; ++k)
            for (int v : {(int)kToneRange[k].lo, (int)kToneRange[k].hi}) {
                if (!v || k == kToneSpace) continue;      // that one is live
                INFO("knob " << k << " at " << v);
                const auto wet = render(f, knob((ToneKnob)k, v));
                double diff = 0;
                for (size_t i = 0; i < wet.size(); ++i) diff += std::abs(wet[i] - dry[wet.size() > dry.size() ? i / 2 : i]);
                CHECK(diff / (double)wet.size() > 20.0);
                CHECK(rms(wet) > rms(dry) * 0.15);
                CHECK(rms(wet) < rms(dry) * 5.0);
            }
    }
}

TEST_CASE("SampleTone: everything at once does not wrap round, and is not cut flat", "[beatflow]") {
    const WavFile f = source(2, 441.0f, 0.99f);
    Tone t;
    for (int k = 0; k < kToneKnobs; ++k) t.v[k] = kToneRange[k].hi;
    const auto d = render(f, t);
    size_t flat = 0;
    for (int16_t x : d) flat += std::abs((int)x) >= 32766;
    CHECK(flat == 0);
}

TEST_CASE("SampleTone: PITCH is an octave, the hits where they were", "[beatflow]") {
    const WavFile f = source(1);
    const auto dry = render(f, Tone{}), up = render(f, knob(kTonePitch, 12)), down = render(f, knob(kTonePitch, -12));
    const int n = crossings(dry, 1000, 9000);
    CHECK(std::abs(crossings(up, 1000, 9000) - 2 * n) < n / 5);
    CHECK(std::abs(crossings(down, 1000, 9000) - n / 2) < n / 5);
    auto level = [](const std::vector<int16_t>& d, size_t from, size_t to) {
        int p = 0;
        for (size_t i = from; i < to; ++i) p = std::max(p, std::abs((int)d[i]));
        return p;
    };
    for (const auto& d : {up, down})
        for (size_t hit = 1; hit < 4; ++hit) CHECK(level(d, hit * 11025, hit * 11025 + 2500) > 2 * level(d, hit * 11025 - 2500, hit * 11025 - 1200));
}

TEST_CASE("SampleTone: a slice alone sounds as it will in the whole", "[beatflow]") {
    const WavFile f = source(2);
    Tone t = knob(kToneChorus, 60);
    t.v[kToneDrive] = 40;
    t.v[kTonePhaser] = 70;
    t.v[kToneFlanger] = 40;
    t.v[kToneTremolo] = 50;
    const auto all = render(f, t);
    const uint32_t from = 22050, to = 33075;
    const auto part = render(f, t, from, to, kRate / 8);
    double diff = 0, e = 0;
    for (size_t i = 0; i < part.size(); ++i) {
        diff += std::pow((double)part[i] - all[i + 2 * from], 2);
        e += std::pow((double)all[i + 2 * from], 2);
    }
    CHECK(diff < e * 0.01);
}

TEST_CASE("SampleTone: the level it reports is of what it wrote", "[beatflow]") {
    const WavFile f = source(1);
    for (int semis : {0, 3}) {
        Peaks p;
        Tone t = knob(kToneDrive, 60);
        t.v[kTonePitch] = (int8_t)semis;
        const auto d = render(f, t, 5000, 40000, 0, &p);
        REQUIRE(p.frames == 35000);
        REQUIRE(p.level.size() == (35000 + p.hop - 1) / p.hop);
        int got = 0, want = 0;
        for (uint16_t x : p.level) got = std::max<int>(got, x);
        for (int16_t x : d) want = std::max(want, std::abs((int)x));
        CHECK(std::abs(got - want) <= 1);
    }
}

TEST_CASE("SampleTone: stopped, or without memory, it says so and holds nothing", "[beatflow]") {
    const WavFile f = source(1);
    const std::string to = tmpPath("bf_tone_no.wav");
    std::string why;
    CHECK_FALSE(renderTone(f, 0, kFrames, 0, knob(kToneDrive, 50), to.c_str(), kMem, [](void*, uint8_t) { return false; }, nullptr, nullptr, &why));
    CHECK(g_held == 0);
    const Allocator none{[](size_t) -> void* { return nullptr; }, [](void*) {}};
    CHECK_FALSE(renderTone(f, 0, kFrames, 0, knob(kToneChorus, 50), to.c_str(), none, nullptr, nullptr, nullptr, &why));
    CHECK(why == "not enough memory");
    CHECK_FALSE(renderTone(f, 100, 100, 0, Tone{}, to.c_str(), kMem, nullptr, nullptr, nullptr, &why));
}

TEST_CASE("SampleTone: in memory it is the file, to the byte, from the card or from what is held", "[beatflow]") {
    for (uint8_t ch : {1, 2}) {
        const WavFile f = source(ch);
        Tone t = knob(kToneFlanger, 30);
        t.v[kToneCrush] = 40;
        for (int semis : {0, -5, 7}) {
            t.v[kTonePitch] = (int8_t)semis;
            const uint32_t from = 11025, to = 40001, lead = 8192;
            const auto want = render(f, t, from, to, lead);
            std::vector<int16_t> held((size_t)(to - from + lead) * ch);
            REQUIRE(readFrames(f, readFileAt, from - lead, to - from + lead, held.data()) == to - from + lead);
            for (const ToneSource& near : {ToneSource{}, ToneSource{held.data(), from - lead, to - from + lead}, ToneSource{held.data(), from - lead, 9000}}) {
                uint32_t bytes = 0;
                std::string why;
                void* wav = renderToneToMemory(f, from, to, lead, t, near, kMem, nullptr, nullptr, bytes, &why);
                REQUIRE(wav);
                REQUIRE(bytes == 44 + want.size() * 2);
                REQUIRE(addMemoryFile("ram:1", wav, bytes, kMem.free));
                WavFile o;
                REQUIRE(openWav("ram:1", o));
                CHECK((o.frames == to - from && o.channels == toneChannels(f, t) && o.rate == f.rate));
                std::vector<int16_t> got(want.size());
                CHECK(readFrames(o, readFileAt, 0, o.frames, got.data()) == o.frames);
                CHECK(got == want);
                dropMemoryFile("ram:1");
                CHECK_FALSE(openWav("ram:1", o));
                CHECK(g_held == 0);
            }
        }
    }
}

TEST_CASE("SampleTone: what moves is stereo, moves, and lets a mono sample be mono without it", "[beatflow]") {
    const WavFile f = source(1);
    CHECK(toneChannels(f, knob(kToneDrive, 50)) == 1);
    CHECK(toneChannels(f, knob(kToneSpace, 50)) == 1);
    for (ToneKnob k : {kToneChorus, kToneFlanger, kTonePhaser, kToneTremolo}) {
        INFO("knob " << (int)k);
        const auto d = render(f, knob(k, 80));
        double sides = 0, all = 0;
        for (size_t i = 0; i < d.size(); i += 2) {
            sides += std::pow((double)d[i] - d[i + 1], 2);
            all += std::pow((double)d[i] + d[i + 1], 2);
        }
        CHECK(sides > all * 0.01);
    }
}
