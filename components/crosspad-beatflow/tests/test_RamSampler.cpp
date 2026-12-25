#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "beatflow/RamSampler.hpp"

#include <cmath>
#include <vector>

using namespace beatflow;

TEST_CASE("RamSampler: a hit starts on its frame and plays its region", "[beatflow]") {
    std::vector<int16_t> pcm(1000, 16384);
    SampleBuf buf{pcm.data(), 1000, 1, 48000};
    SoundSet set;
    set.pad[0] = Sound{&buf, 0, 500, 1.0f, 0.0f, 1.0f, 0};
    RamSampler s;
    s.publish(0, &set);
    std::vector<float> out(128 * 2, 0.0f);
    const float gain[2] = {1.0f, 1.0f};
    s.trigger(0, 0, 127, 40);
    s.render(out.data(), 128, gain);
    CHECK(out[2 * 39] == 0.0f);                       // nothing before its frame
    CHECK(out[2 * 120] > 0.45f);                      // after the attack: the region's level
    CHECK(s.active() == 1);
    for (int i = 0; i < 6; ++i) {
        std::fill(out.begin(), out.end(), 0.0f);
        s.render(out.data(), 128, gain);
    }
    CHECK(s.active() == 0);                           // 500 frames played out
}

TEST_CASE("RamSampler: a choke group cuts the voice before it", "[beatflow]") {
    std::vector<int16_t> pcm(48000, 8000);
    SampleBuf buf{pcm.data(), 48000, 1, 48000};
    SoundSet set;
    set.pad[6] = Sound{&buf, 0, 0, 1.0f, 0.0f, 1.0f, 1};   // closed hat
    set.pad[7] = Sound{&buf, 0, 0, 1.0f, 0.0f, 1.0f, 1};   // open hat
    RamSampler s;
    s.publish(0, &set);
    std::vector<float> out(64 * 2);
    const float gain[2] = {1.0f, 1.0f};
    s.trigger(0, 7, 127, 0);
    s.render(out.data(), 64, gain);
    s.trigger(0, 6, 127, 0);
    for (int i = 0; i < 8; ++i) s.render(out.data(), 64, gain);
    CHECK(s.active() == 1);
}

TEST_CASE("RamSampler: a new set drops the track's voices and is acknowledged", "[beatflow]") {
    std::vector<int16_t> pcm(48000, 8000);
    SampleBuf buf{pcm.data(), 48000, 1, 48000};
    SoundSet a, b;
    a.pad[0] = Sound{&buf, 0, 0, 1.0f, 0.0f, 1.0f, 0};
    RamSampler s;
    s.publish(1, &a);
    std::vector<float> out(64 * 2);
    const float gain[2] = {1.0f, 1.0f};
    s.trigger(1, 0, 127, 0);
    s.render(out.data(), 64, gain);
    CHECK(s.active() == 1);
    s.publish(1, &b);
    CHECK(s.acked(1) == &a);
    s.render(out.data(), 64, gain);
    CHECK(s.acked(1) == &b);
    CHECK(s.active() == 0);
}

TEST_CASE("RamSampler: a pitched set plays the nearest zone at the note, an octave up twice as fast", "[beatflow]") {
    std::vector<int16_t> pcm(48000);
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = (int16_t)i;   // a ramp: position is readable
    SampleBuf buf{pcm.data(), 48000, 1, 48000};
    SoundSet set;
    set.pitched = true;
    set.pad[0] = Sound{&buf, 0, 0, 1.0f, 0.0f, 1.0f, 0, 36.0f};
    RamSampler s;
    s.setOutputRate(48000);
    s.publish(2, &set);
    std::vector<float> out(256 * 2, 0.0f);
    const float gain[3] = {1.0f, 1.0f, 1.0f};
    s.trigger(2, 48, 127, 0);
    s.render(out.data(), 256, gain);
    // Past the attack, frame i reads position 2i of the ramp.
    CHECK(out[2 * 200] * 32768.0f == Catch::Approx(400.0f).margin(1.0f));
}

TEST_CASE("RamSampler: a sample at another rate is played at its own speed", "[beatflow]") {
    std::vector<int16_t> pcm(48000);
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = (int16_t)i;
    SampleBuf buf{pcm.data(), 48000, 1, 22050};
    SoundSet set;
    set.pad[0] = Sound{&buf};
    RamSampler s;
    s.setOutputRate(44100);
    s.publish(0, &set);
    std::vector<float> out(256 * 2, 0.0f);
    const float gain[3] = {1.0f, 1.0f, 1.0f};
    s.trigger(0, 0, 127, 0);
    s.render(out.data(), 256, gain);
    CHECK(out[2 * 200] * 32768.0f == Catch::Approx(100.0f).margin(1.0f));
}

TEST_CASE("RamSampler: a held note loops until its release, then fades out", "[beatflow]") {
    std::vector<int16_t> pcm(1000, 8000);
    SampleBuf buf{pcm.data(), 1000, 1, 48000};
    SoundSet set;
    set.pitched = true;
    set.releaseFrames = 100;
    set.pad[0] = Sound{&buf, 0, 0, 1.0f, 0.0f, 1.0f, 0, 36.0f, 200, 800};
    RamSampler s;
    s.setOutputRate(48000);
    s.publish(2, &set);
    std::vector<float> out(512 * 2);
    const float gain[3] = {1.0f, 1.0f, 1.0f};
    s.trigger(2, 36, 127, 0);
    for (int i = 0; i < 20; ++i) s.render(out.data(), 512, gain);   // 10240 frames: far past the sample
    CHECK(s.active() == 1);
    s.release(2, 36, 10);
    s.render(out.data(), 512, gain);
    CHECK(s.active() == 0);
}

TEST_CASE("RamSampler: a pad changed in the kit leaves the others sounding", "[beatflow]") {
    std::vector<int16_t> a(4000, 10000), b(4000, 10000), c(4000, 10000);
    SampleBuf ba{a.data(), 4000, 1, 44100}, bb{b.data(), 4000, 1, 44100}, bc{c.data(), 4000, 1, 44100};
    SoundSet one, two;
    one.pad[0].buf = &ba;
    one.pad[1].buf = &bb;
    two = one;
    two.pad[1].buf = &bc;
    RamSampler s;
    s.publish(kDrums, &one);
    s.trigger(kDrums, 0, 127, 0);
    s.trigger(kDrums, 1, 127, 0);
    float out[128] = {};
    const float gain[RamSampler::kTracks] = {1, 1, 1, 1};
    s.render(out, 64, gain);
    CHECK(s.active() == 2);
    s.publish(kDrums, &two);
    s.render(out, 64, gain);
    CHECK(s.active() == 1);
    CHECK(s.acked(kDrums) == &two);
}

TEST_CASE("RamSampler: a pad's mix is its own", "[beatflow]") {
    std::vector<int16_t> a(4000, 16000);
    SampleBuf ba{a.data(), 4000, 1, 44100};
    SoundSet set;
    set.pad[0].buf = set.pad[1].buf = &ba;
    RamSampler s;
    s.publish(kDrums, &set);
    s.setPadMix(1, PadMix{50, -50, 0});
    const float gain[RamSampler::kTracks] = {1, 1, 1, 1};
    auto last = [&](uint8_t pad, int c) {
        s.stopAll();
        s.trigger(kDrums, pad, 127, 0);
        float out[256] = {};
        s.render(out, 128, gain);
        return out[254 + c];
    };
    const float full = last(0, 0);
    CHECK(full > 0.4f);
    CHECK(std::fabs(last(1, 0) - full / 2) < 0.01f);   // half as loud, all left
    CHECK(std::fabs(last(1, 1)) < 0.01f);
}
