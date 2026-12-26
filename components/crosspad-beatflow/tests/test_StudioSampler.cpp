#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "StudioRig.hpp"
#include "beatflow/BeatFile.hpp"

#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>

#include <crosspad/platform/PosixFileSystem.hpp>

// The card of these tests: the host's own files.
crosspad::IFileSystem& crosspad::getFileSystem() {
    static PosixFileSystem fs;
    return fs;
}

using namespace beatflow;

TEST_CASE("StudioSampler: a hit starts on its frame and plays its region", "[beatflow]") {
    StudioRig r;
    r.pad(kDrums, 0, r.sound(std::vector<int16_t>(1000, 16384)), 0, 0);
    r.s.trigger(kDrums, 0, 127, 40);
    auto out = r.block(128);
    CHECK(out[2 * 39] == 0.0f);                       // nothing before its frame
    CHECK(out[2 * 120] > 0.45f);                      // after the attack: the region's level
    CHECK(r.s.active() == 1);
    for (int i = 0; i < 8; ++i) r.block(128);
    CHECK(r.s.active() == 0);                         // 1000 frames played out
}

TEST_CASE("StudioSampler: where a block is cut makes no difference to what is heard", "[beatflow]") {
    std::vector<int16_t> pcm(6000);
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = (int16_t)(12000 * std::sin(i * 0.05));
    auto play = [&](uint32_t block) {
        StudioRig r;
        const std::string p = r.sound(pcm);
        r.pad(kDrums, 0, p, 0, 0);
        r.pad(kDrums, 1, p, 1000, 0);
        r.pad(kSample, 0, p, 0, 0);
        r.zone(kBass, pcm, 36, 0, 0);
        struct { uint8_t track, id; uint32_t at; } hits[] = {{kDrums, 0, 100}, {kBass, 43, 777}, {kDrums, 1, 1300}, {kDrums, 0, 1300}, {kSample, 0, 2049}};
        std::vector<float> all;
        for (uint32_t at = 0; at < 8192; at += block) {
            for (auto& h : hits)
                if (h.at >= at && h.at < at + block) r.s.trigger(h.track, h.id, 100, h.at - at);
            auto b = r.block(block);
            all.insert(all.end(), b.begin(), b.end());
        }
        return all;
    };
    const auto a = play(64), b = play(512), c = play(1024);
    float most = 0, loud = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        most = std::max({most, std::fabs(a[i] - b[i]), std::fabs(a[i] - c[i])});
        loud = std::max(loud, std::fabs(a[i]));
    }
    CHECK(loud > 0.3f);
    CHECK(most < 0.01f);                              // the pitched gain ramps a block at a time
}

TEST_CASE("StudioSampler: a choke group cuts the voice before it", "[beatflow]") {
    StudioRig r;
    const std::string p = r.sound(std::vector<int16_t>(48000, 8000));
    r.pad(kDrums, 6, p, 0, 0, 1);                     // closed hat
    r.pad(kDrums, 7, p, 0, 0, 1);                     // open hat
    r.s.trigger(kDrums, 7, 127, 0);
    r.block(64);
    r.s.trigger(kDrums, 6, 127, 0);
    for (int i = 0; i < 8; ++i) r.block(64);
    CHECK(r.s.active() == 1);
}

TEST_CASE("StudioSampler: a layer a velocity", "[beatflow]") {
    StudioRig r;
    crosspad::KitPad kp;
    for (int16_t level : {4000, 16000}) {
        const uint16_t slot = r.store[kDrums].load(r.sound(std::vector<int16_t>(4000, level)).c_str(), 4000);
        kp.layers[kp.layerCount++] = {slot, 0, 0};
    }
    r.s.setPad(kDrums, 2, kp);
    r.s.trigger(kDrums, 2, 40, 0);
    CHECK(r.block(128)[250] == Catch::Approx(4000 / 32768.0f * 40 / 127).margin(0.002));
    r.s.trigger(kDrums, 2, 120, 0);
    CHECK(r.block(256)[510] == Catch::Approx(16000 / 32768.0f * 120 / 127).margin(0.002));
}

TEST_CASE("StudioSampler: a synth pad sounds without a sample", "[beatflow]") {
    StudioRig r;
    crosspad::KitPad kp;
    kp.synth = true;
    r.s.setPad(kDrums, 0, kp);
    r.s.trigger(kDrums, 0, 127, 0);
    float peak = 0;
    for (float x : r.block(1024)) peak = std::max(peak, std::fabs(x));
    CHECK(peak > 0.05f);
}

TEST_CASE("StudioSampler: a pad changed while it sounds plays out, then its head goes back", "[beatflow]") {
    StudioRig r;
    r.pad(kDrums, 0, r.sound(std::vector<int16_t>(4000, 10000)), 0, 0);
    r.pad(kDrums, 1, r.sound(std::vector<int16_t>(4000, 10000)), 0, 0);
    r.s.trigger(kDrums, 0, 127, 0);
    r.s.trigger(kDrums, 1, 127, 0);
    r.block(64);
    CHECK(r.s.active() == 2);
    r.pad(kDrums, 1, r.sound(std::vector<int16_t>(4000, 5000)), 0, 0);
    CHECK_FALSE(r.s.sweep(kDrums));
    r.block(64);
    CHECK(r.s.active() == 2);                         // both still sound
    CHECK(r.store[kDrums].slotCount() == 3);
    for (int i = 0; i < 80; ++i) r.block(64);
    CHECK(r.s.sweep(kDrums));
    CHECK(r.store[kDrums].slotCount() == 2);
}

TEST_CASE("StudioSampler: a pitched track plays the zone at the note, an octave up twice as fast", "[beatflow]") {
    std::vector<int16_t> pcm(48000);
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = (int16_t)(i / 2);   // a ramp: position is readable
    StudioRig r;
    r.zone(kBass, pcm, 36, 0, 0);
    r.s.trigger(kBass, 48, 127, 0);
    r.block(512);
    const auto a = r.block(128), b = r.block(128);
    CHECK((b[0] - a[0]) / a[0] == Catch::Approx(0.25f).margin(0.01f));   // at frame 1024 after 512, 256 on after 128
}

TEST_CASE("StudioSampler: a held note loops until its release, then fades out", "[beatflow]") {
    StudioRig r;
    r.zone(kPitch, std::vector<int16_t>(1000, 8000), 36, 200, 800, 5.0f);
    r.s.trigger(kPitch, 36, 127, 0);
    for (int i = 0; i < 20; ++i) r.block(512);        // far past the sample
    CHECK(r.s.active() == 1);
    r.s.release(kPitch, 36, 10);
    r.block(512);
    r.block(512);
    CHECK(r.s.active() == 0);
}

TEST_CASE("StudioSampler: a drum pad's mix is its own", "[beatflow]") {
    StudioRig r;
    const std::string p = r.sound(std::vector<int16_t>(4000, 16000));
    r.pad(kDrums, 0, p, 0, 0);
    r.pad(kDrums, 1, p, 0, 0);
    r.s.setPadMix(1, PadMix{50, -50, 0});
    auto last = [&](uint8_t pad, int c) {
        r.s.hush(kDrums);
        r.block(256);
        r.s.trigger(kDrums, pad, 127, 0);
        return r.block(128)[254 + c];
    };
    const float full = last(0, 0);
    CHECK(full > 0.4f);
    CHECK(std::fabs(last(1, 0) - full / 2) < 0.01f);  // half as loud, all left
    CHECK(std::fabs(last(1, 1)) < 0.01f);
    r.pad(kDrums, 1, p, 0, 0);                        // another sound there keeps the mix
    CHECK(std::fabs(last(1, 0) - full / 2) < 0.01f);
}

TEST_CASE("StudioSampler: a sequence follows another until it has pads of its own", "[beatflow]") {
    StudioRig r;
    const std::string loud = r.sound(std::vector<int16_t>(4000, 16000)), low = r.sound(std::vector<int16_t>(4000, 4000));
    r.pad(kDrums, 0, loud, 0, 0);
    auto level = [&](uint8_t seq) {
        r.s.hush(kDrums);
        for (int i = 0; i < 4; ++i) r.block(256);
        r.s.trigger(kDrums, 0, 127, 0, seq);
        return r.block(128)[254];
    };
    const float full = level(0);
    CHECK(level(5) == full);
    REQUIRE(r.s.own(5));
    CHECK(level(5) == full);
    CHECK(r.store[kDrums].slotCount() == 1);          // the same sound is there once
    crosspad::KitPad kp;
    kp.layers[0] = {r.store[kDrums].load(low.c_str(), 32768, 0, 0), 0, 0};
    kp.layerCount = 1;
    REQUIRE(r.s.setPad(kDrums, 0, kp, 5));
    CHECK(level(0) == full);
    CHECK(std::fabs(level(5) - full / 4) < 0.01f);
    r.s.setPadMix(0, PadMix{50, 0, 0}, 5);
    CHECK(level(0) == full);
    CHECK(std::fabs(level(5) - full / 8) < 0.01f);
    r.s.follow(6, 5);                                 // a copy, at once; its mix is its own
    CHECK(std::fabs(level(6) - full / 4) < 0.01f);
    // What sounds in one is not touched by the mix of another.
    r.s.hush(kDrums);
    for (int i = 0; i < 4; ++i) r.block(256);
    r.s.trigger(kDrums, 0, 127, 0, 0);
    r.block(128);
    r.s.setPadMix(0, PadMix{10, 0, 0}, 5);
    CHECK(r.block(128)[254] == full);
    // Heads go once no sequence names them.
    r.s.follow(6, 0);
    r.s.hush(kDrums);
    for (int i = 0; i < 4; ++i) r.block(256);
    CHECK(r.s.sweep(kDrums));
    CHECK(r.store[kDrums].slotCount() == 2);
    r.s.disown(5);
    level(0);
    CHECK(std::fabs(level(5) - full / 10) < 0.01f);   // the first's sound, at the mix it was given
    r.s.sweep(kDrums);
    CHECK(r.store[kDrums].slotCount() == 1);
}

TEST_CASE("StudioSampler: past its head a sound comes from the card, frame for frame", "[beatflow]") {
    constexpr uint32_t kFrames = 200000;
    for (uint32_t start : {0u, 1234u}) {
        std::vector<int16_t> pcm(kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) pcm[i] = (int16_t)(12000 * std::sin(i * 0.013) + (i * 7919u) % 3000);
        StudioRig a, b;
        a.pad(kSample, 0, a.sound(pcm), start, 0, 0, kFrames);
        b.pad(kSample, 0, b.sound(pcm), start, 0, 0, 9000);
        a.s.trigger(kSample, 0, 127, 5);
        b.s.trigger(kSample, 0, 127, 5);
        uint32_t blocks = 0, bad = 0;
        do {
            const auto x = a.block(64), y = b.block(64);
            for (int i = 0; i < 128; ++i) bad += std::fabs(x[i] - y[i]) > 1e-6f;
            ++blocks;
        } while (a.s.active() || b.s.active());
        CHECK(bad == 0);
        CHECK(b.s.starved() == 0);
        CHECK(blocks > (kFrames - start) / 64 - 2);
        b.s.serviceStreams();
        CHECK(b.pool.stats().blocksUsed == 0);        // the ring is back
    }
}

TEST_CASE("StudioSampler: more voices than rings held, and the pool grows", "[beatflow]") {
    StudioRig r(1);
    for (uint8_t p = 0; p < 6; ++p) r.pad(kDrums, p, r.sound(std::vector<int16_t>(100000, 1000)), 0, 0, 0, 16000);
    for (uint8_t p = 0; p < 6; ++p) r.s.trigger(kDrums, p, 127, 0);
    for (int i = 0; i < 1000; ++i) r.block(64);
    CHECK(r.s.active() == 6);
    CHECK(r.s.starved() == 0);
    CHECK(r.pool.stats().pages >= 6);
    r.s.closeStreams();
    CHECK(r.s.active() == 0);
    CHECK(r.pool.stats().blocksUsed == 0);
}

TEST_CASE("StudioSampler: the sample uncut says where it is, a slice stops it", "[beatflow]") {
    StudioRig r;
    const std::string p = r.sound(std::vector<int16_t>(100000, 9000));
    r.pad(kSample, 0, p, 0, 5000);
    r.s.setWhole(p.c_str(), 44100, 100000);
    CHECK(r.s.wholeAt() == -1);
    r.s.trigger(kSample, StudioSampler::kWhole, 127, 0);
    for (int i = 0; i < 100; ++i) r.block(64);
    CHECK(r.s.wholeAt() == Catch::Approx(6400).margin(256));
    r.s.trigger(kSample, 0, 127, 0);
    for (int i = 0; i < 10; ++i) r.block(64);
    CHECK(r.s.wholeAt() == -1);
    CHECK_FALSE(r.s.wholeBusy());
    CHECK(r.s.active() == 1);
}

TEST_CASE("CardSound: 24 bit is narrowed, a copy is the part asked for", "[beatflow]") {
    const uint32_t n = 5000;
    std::vector<uint8_t> f(44 + n * 6);
    wavHeader(f.data(), 2, 48000, n);
    f[34] = 24; f[32] = 6;
    const uint32_t bytes = n * 6;
    for (int i = 0; i < 4; ++i) f[40 + i] = (uint8_t)(bytes >> (8 * i));
    for (uint32_t i = 0; i < n * 2; ++i) {
        const int16_t v = (int16_t)(i * 3 - 9000);
        f[44 + 3 * i] = 0x55;
        f[45 + 3 * i] = (uint8_t)v;
        f[46 + 3 * i] = (uint8_t)(v >> 8);
    }
    std::FILE* o = std::fopen("/tmp/bf_24.wav", "wb");
    REQUIRE(o);
    std::fwrite(f.data(), 1, f.size(), o);
    std::fclose(o);
    WavFile w;
    REQUIRE(openWav("/tmp/bf_24.wav", w));
    CHECK(w.frames == n);
    std::vector<int16_t> d(n * 2 + 1, 77);
    REQUIRE(readFrames(w, readFileAt, 10, n, d.data()) == n - 10);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < (n - 10) * 2; ++i) bad += d[i] != (int16_t)((i + 20) * 3 - 9000);
    CHECK(bad == 0);
    REQUIRE(copyWav(w, 100, 2100, 1.0f, 44100, "/tmp/bf_copy.wav"));
    WavFile c;
    REQUIRE(openWav("/tmp/bf_copy.wav", c));
    CHECK(c.frames == 2000);
    CHECK(c.rate == 44100);
    CHECK(c.bits == 16);
    int16_t first[2];
    REQUIRE(readFrames(c, readFileAt, 0, 1, first) == 1);
    CHECK(first[0] == 200 * 3 - 9000);
    CHECK(!openWav("/tmp/bf_missing.wav", c));
}
