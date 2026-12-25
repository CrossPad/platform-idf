#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "beatflow/BeatFile.hpp"
#include "beatflow/CardSound.hpp"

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

namespace {
/// A file on the card, only its first frames held, against the same sound whole.
void streamed(uint8_t ch, float ratio, uint32_t start, uint32_t headFrames) {
    constexpr uint32_t kFrames = 200000;
    std::vector<int16_t> pcm(kFrames * ch);
    for (uint32_t i = 0; i < pcm.size(); ++i) pcm[i] = (int16_t)(12000 * std::sin(i * 0.013) + (i * 7919u) % 3000);
    SampleBuf whole{pcm.data(), kFrames, ch, 44100};
    const std::string path = "/tmp/bf_stream.wav";
    REQUIRE(writeWav(path.c_str(), whole));
    WavFile file;
    REQUIRE(openWav(path, file));
    REQUIRE(file.frames == kFrames);
    std::vector<int16_t> head(headFrames * ch);
    REQUIRE(readFrames(file, readFileAt, start, headFrames, head.data()) == headFrames);
    SampleBuf part{head.data(), kFrames, ch, 44100};
    part.file = &file;
    part.at = start;
    part.held = headFrames;

    crosspad::BlockPool pool;
    crosspad::BlockPool::Config c;
    c.blockBytes = 16384;
    c.pageBytes = 6 * 16384;
    c.maxPages = 2;
    c.alloc = [](size_t n, void*) { return std::malloc(n); };
    c.free = [](void* p, void*) { std::free(p); };
    REQUIRE(pool.configure(c));
    REQUIRE(pool.reserve(12) == 12);
    auto a = std::make_unique<RamSampler>(), b = std::make_unique<RamSampler>();
    b->setCard(&pool, readFileAt);
    SoundSet sa, sb;
    sa.pad[0].buf = &whole;
    sb.pad[0].buf = &part;
    sa.pad[0].start = sb.pad[0].start = start;
    sa.pad[0].ratio = sb.pad[0].ratio = ratio;
    a->publish(kSample, &sa);
    b->publish(kSample, &sb);
    const float gain[RamSampler::kTracks] = {1, 1, 1, 1};
    a->trigger(kSample, 0, 127, 5);
    b->trigger(kSample, 0, 127, 5);
    uint32_t blocks = 0, bad = 0;
    do {
        float x[128] = {}, y[128] = {};
        a->render(x, 64, gain);
        b->render(y, 64, gain);
        b->serviceStreams();
        for (int i = 0; i < 128; ++i) bad += std::fabs(x[i] - y[i]) > 1e-6f;
        ++blocks;
    } while (a->active() || b->active());
    CHECK(bad == 0);
    CHECK(b->starved() == 0);
    CHECK(blocks > (uint32_t)((kFrames - start) / ratio / 64) - 2);
    b->serviceStreams();
    CHECK(pool.stats().blocksUsed == 0);     // the ring is back

    // Nobody fills the ring: the head, then silence, and it still ends in time.
    b->trigger(kSample, 0, 127, 0);
    uint32_t n = 0;
    for (float z[128]; n < 20000; ++n) { b->render(z, 64, gain); if (!b->active()) break; }
    CHECK(b->starved() > 0);
    CHECK(n < blocks + 4);
    b->closeStreams();
    CHECK(pool.stats().blocksUsed == 0);
}
}

TEST_CASE("RamSampler: past its head a sound comes from the card, frame for frame", "[beatflow]") {
    streamed(2, 1.0f, 0, 4096);
    streamed(1, 1.0f, 1234, 9000);
    streamed(2, 1.37f, 777, 5000);
    streamed(1, 2.9f, 0, 16384);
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
