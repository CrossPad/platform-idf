#include <catch2/catch_test_macros.hpp>

#include "beatflow/BeatFile.hpp"
#include "beatflow/MicClean.hpp"

#include <crosspad/dsp/PortableFft.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace beatflow;

namespace {
constexpr uint32_t kRate = 44100;
const MicMemory kMem{std::malloc, std::free};

/// Half a second of a tone in every second, in a room: noise of each mic's own, and a 25 Hz rumble in both.
std::vector<int16_t> room(float seconds, float tone, float noise, float rumble, bool gaps) {
    std::mt19937 rng(7);
    std::normal_distribution<float> n(0.0f, noise);
    std::vector<int16_t> d((size_t)(seconds * kRate) * 2);
    for (size_t i = 0; i < d.size() / 2; ++i) {
        const float t = (float)i / kRate, on = !gaps || std::fmod(t, 1.0f) >= 0.5f ? 1.0f : 0.0f;
        const float both = on * tone * std::sin(6.2831853f * 1000.0f * t) + rumble * std::sin(6.2831853f * 25.0f * t);
        d[2 * i] = (int16_t)(both + n(rng));
        d[2 * i + 1] = (int16_t)(both + n(rng));
    }
    return d;
}

struct Result {
    MicCleaned how;
    WavFile file;
    std::vector<int16_t> pcm;
    float rms(float from, float to) const {
        double e = 0;
        const size_t a = (size_t)(from * kRate) * file.channels, b = (size_t)(to * kRate) * file.channels;
        for (size_t i = a; i < b; ++i) e += (double)pcm[i] * pcm[i];
        return (float)std::sqrt(e / (double)(b - a));
    }
};

Result clean(std::vector<int16_t> d, MicRoom* room = nullptr) {
    MicRoom fresh;
    SampleBuf b;
    b.data = d.data();
    b.frames = (uint32_t)d.size() / 2;
    b.channels = 2;
    REQUIRE(writeWav("mic_in.wav", b));
    WavFile in;
    REQUIRE(openWav("mic_in.wav", in));
    crosspad::PortableFft fft;
    Result r;
    REQUIRE(cleanMicTake(in, "mic_out.wav", fft, kMem, room ? *room : fresh, r.how));
    REQUIRE(openWav("mic_out.wav", r.file));
    CHECK(r.file.frames == in.frames);
    r.pcm.resize((size_t)r.file.frames * r.file.channels);
    REQUIRE(readFrames(r.file, readFileAt, 0, r.file.frames, r.pcm.data()) == r.file.frames);
    std::remove("mic_in.wav");
    std::remove("mic_out.wav");
    return r;
}
} // namespace

TEST_CASE("MicClean: a room's noise and rumble go, the sound stays and is louder", "[beatflow]") {
    const Result r = clean(room(4.3f, 4000.0f, 60.0f, 300.0f, true));
    CHECK(r.how.mono);
    CHECK(r.file.channels == 1);
    CHECK(r.how.denoised);
    CHECK(!r.how.clipped);
    const float tone = r.rms(1.6f, 1.9f) / r.how.gain, quiet = r.rms(1.1f, 1.4f) / r.how.gain;
    CHECK(std::fabs(20.0f * std::log10(tone / (4000.0f / std::sqrt(2.0f)))) < 0.3f);
    CHECK(quiet < 12.0f);                    // 60 of noise a mic and 212 of rumble went in
    CHECK(r.how.gain > 6.5f);
    CHECK(r.rms(2.6f, 2.9f) > 18000.0f);
    // The attack is not faded in.
    CHECK(r.rms(2.503f, 2.510f) > 0.9f * r.rms(2.6f, 2.9f));
}

TEST_CASE("MicClean: one short hit on a pad is cleaned like a long take", "[beatflow]") {
    std::vector<int16_t> d = room(1.0f, 0.0f, 100.0f, 0.0f, true);
    for (size_t i = 0; i < 530; ++i) {         // 12 ms
        const int hit = (int)(12000.0f * std::sin(0.14f * (float)i));
        d[2 * (30000 + i)] = (int16_t)(d[2 * (30000 + i)] + hit);
        d[2 * (30000 + i) + 1] = (int16_t)(d[2 * (30000 + i) + 1] + hit);
    }
    const Result r = clean(d);
    CHECK(r.how.denoised);
    CHECK(r.rms(0.2f, 0.6f) / r.how.gain < 25.0f);     // 71 once the two are one
}

TEST_CASE("MicClean: the whistle USB brings goes, though it wanders", "[beatflow]") {
    std::vector<int16_t> d = room(3.0f, 6000.0f, 20.0f, 0.0f, true);
    double ph = 0;
    for (size_t i = 0; i < d.size() / 2; ++i) {
        ph += 6.2831853 * (3750.0 + 90.0 * std::sin((double)i / 20000.0)) / kRate;
        const int whistle = (int)(200.0 * std::sin(ph));
        d[2 * i] = (int16_t)(d[2 * i] + whistle);
        d[2 * i + 1] = (int16_t)(d[2 * i + 1] + whistle);
    }
    const Result r = clean(d);
    CHECK(r.how.denoised);
    CHECK(r.rms(1.1f, 1.4f) / r.how.gain < 6.0f);      // 142 went in
    CHECK(std::fabs(20.0f * std::log10(r.rms(1.6f, 1.9f) / r.how.gain / (6000.0f / std::sqrt(2.0f)))) < 0.3f);
}

TEST_CASE("MicClean: a take with no quiet is cleaned of what an earlier one taught", "[beatflow]") {
    const auto whistle = [](std::vector<int16_t> d) {
        for (size_t i = 0; i < d.size(); ++i) d[i] = (int16_t)(d[i] + (int)(200.0 * std::sin(0.55 * (double)(i / 2))));
        return d;
    };
    MicRoom room_;
    REQUIRE(clean(whistle(room(2.0f, 6000.0f, 60.0f, 0.0f, true)), &room_).how.denoised);
    CHECK(room_.one.known);
    CHECK(room_.two.known);
    const std::vector<int16_t> held = whistle(room(0.6f, 1500.0f, 60.0f, 0.0f, false));
    const Result with = clean(held, &room_), without = clean(held);
    CHECK(with.how.remembered);
    CHECK(!without.how.denoised);
    // What is not the tone itself, at the tone's level in.
    const auto rest = [](const Result& r) {
        double c = 0, s = 0, e = 0;
        const size_t a = 8000, n = 11025;
        for (size_t i = 0; i < n; ++i) {
            const double w = 6.283185307 * 1000.0 * (double)(a + i) / kRate, x = r.pcm[a + i] / r.how.gain;
            c += x * std::cos(w), s += x * std::sin(w), e += x * x;
        }
        const double tone = 2.0 * (c * c + s * s) / (double)n;
        CHECK(std::fabs(10.0 * std::log10(tone / (double)n / (1500.0 * 1500.0 / 2.0))) < 0.3);
        return std::sqrt((e - tone) / (double)n);
    };
    CHECK(rest(without) > 130.0);
    CHECK(rest(with) < 25.0);
}

TEST_CASE("MicClean: one short take is enough to learn from", "[beatflow]") {
    std::vector<int16_t> d = room(0.5f, 0.0f, 60.0f, 0.0f, true);
    for (size_t i = 0; i < 14000; ++i) {                // a hit that rings, 0.1 s of quiet before it
        const int v = (int)(12000.0 * std::exp(-(double)i / 3000.0) * std::sin(0.1 * (double)i));
        d[2 * (5000 + i)] = (int16_t)(d[2 * (5000 + i)] + v);
        d[2 * (5000 + i) + 1] = (int16_t)(d[2 * (5000 + i) + 1] + v);
    }
    CHECK(clean(d).how.denoised);
}

TEST_CASE("MicClean: a held sound under one hit is not taken for noise", "[beatflow]") {
    std::vector<int16_t> d = room(1.0f, 1000.0f, 20.0f, 0.0f, false);
    for (size_t i = 0; i < 1060; ++i) d[2 * 30000 + i] = (int16_t)(i / 2 % 40 < 20 ? 25000 : -25000);
    CHECK(!clean(d).how.denoised);
}

TEST_CASE("MicClean: a take with no quiet in it is not eaten", "[beatflow]") {
    const Result r = clean(room(2.0f, 4000.0f, 60.0f, 0.0f, false));
    CHECK(!r.how.denoised);
    CHECK(std::fabs(20.0f * std::log10(r.rms(0.5f, 1.5f) / r.how.gain / (4000.0f / std::sqrt(2.0f)))) < 0.3f);
}

TEST_CASE("MicClean: two different sounds stay two, a clipped take is told, a very short one passes", "[beatflow]") {
    std::vector<int16_t> two = room(1.0f, 0.0f, 30.0f, 0.0f, true);
    for (size_t i = 0; i < two.size() / 2; ++i) {
        two[2 * i] = (int16_t)(5000 * std::sin(0.05 * (double)i));
        two[2 * i + 1] = (int16_t)(5000 * std::sin(0.083 * (double)i));
    }
    const Result r = clean(two);
    CHECK(!r.how.mono);
    CHECK(r.file.channels == 2);
    std::vector<int16_t> loud = room(1.0f, 4000.0f, 10.0f, 0.0f, true);
    for (int i = 0; i < 20; ++i) loud[(size_t)(60000 + i)] = 32767;
    CHECK(clean(loud).how.clipped);
    CHECK(clean(room(0.01f, 4000.0f, 10.0f, 0.0f, false)).pcm.size() == 441);
    CHECK(clean(std::vector<int16_t>(20000, 0)).rms(0.0f, 0.2f) == 0.0f);
}
