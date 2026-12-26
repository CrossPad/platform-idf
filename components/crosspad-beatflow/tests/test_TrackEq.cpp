#include <catch2/catch_test_macros.hpp>

#include "beatflow/BeatPlayer.hpp"
#include "beatflow/TrackEq.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using namespace beatflow;

namespace {
/// dB a sine at @p hz gains.
float gain(TrackEq& eq, float hz) {
    std::vector<float> io(2 * 44100);
    for (int i = 0; i < 44100; ++i) io[2 * i] = io[2 * i + 1] = 0.25f * std::sin(6.2831853f * hz * (float)i / 44100.0f);
    for (int at = 0; at < 44100; at += 64) eq.process(&io[2 * at], std::min(64, 44100 - at));
    float peak = 0;
    for (int i = 22050; i < 44100; ++i) peak = std::max(peak, std::fabs(io[2 * i + 1]));
    return 20.0f * std::log10(peak / 0.25f);
}
bool near(float a, float b, float by) { return std::fabs(a - b) < by; }
}

TEST_CASE("TrackEq: each band moves its own end of the sound", "[beatflow]") {
    TrackEq eq;
    int8_t low[] = {12, 0, 0}, mid[] = {0, -12, 0}, high[] = {0, 0, 6}, flat[] = {0, 0, 0};
    eq.set(flat, 44100);
    CHECK(!eq.active());
    eq.set(low, 44100);
    CHECK(eq.active());
    CHECK(near(gain(eq, 30), 12, 1.0f));
    CHECK(near(gain(eq, 5000), 0, 0.2f));
    eq.set(mid, 44100);
    CHECK(near(gain(eq, 1000), -12, 0.3f));
    CHECK(near(gain(eq, 40), 0, 0.3f));
    eq.set(high, 44100);
    CHECK(near(gain(eq, 16000), 6, 0.6f));
    CHECK(near(gain(eq, 200), 0, 0.2f));
    int8_t all[] = {12, 12, 12};                           // the most of everything stays a filter
    eq.set(all, 48000);
    CHECK(gain(eq, 1000) < 20.0f);
}

TEST_CASE("BeatPlayer: a frozen track goes through its equalizer, the others do not", "[beatflow]") {
    auto engine = std::make_unique<BeatEngine>();
    auto player = std::make_unique<BeatPlayer>(*engine);
    player->setRate(44100);
    MasterSettings off;
    off.on = false;
    player->master().set(off);
    for (uint8_t t = 0; t < kTracks; ++t) player->setLevel(t, 1.0f);
    std::vector<float> out(1024);
    player->render(out.data(), 0);
    FrozenAudio f;
    f.frames = engine->loopFrames(0);
    std::vector<int16_t> pcm(2 * (size_t)f.frames);
    for (uint32_t i = 0; i < f.frames; ++i) pcm[2 * i] = pcm[2 * i + 1] = (int16_t)(3000 * std::sin(6.2831853 * 1000 * i / 44100));
    f.pcm = pcm.data();
    f.seq = 0;
    f.track = kBass;
    Cmd c;
    c.type = CmdType::Freeze; c.a = kBass; c.ptr = &f;
    engine->pushCmd(c);
    c = Cmd{};
    c.type = CmdType::Play;
    engine->pushCmd(c);
    auto level = [&] {
        float peak = 0;
        for (int k = 0; k < 40; ++k) {
            std::fill(out.begin(), out.end(), 0.0f);
            player->render(out.data(), 512);               // longer than a block of its own
            if (k > 10) for (float x : out) peak = std::max(peak, std::fabs(x));
        }
        return peak;
    };
    const float plain = level();
    CHECK(near(plain, 3000.0f / 32768.0f, 0.002f));
    player->setEq(kDrums, kEqMid, 12);                     // silent: nothing of it is heard
    CHECK(near(level(), plain, 0.002f));
    player->setEq(kBass, kEqMid, 12);
    CHECK(near(20.0f * std::log10(level() / plain), 12, 0.4f));
    player->setEq(kBass, kEqMid, 0);
    CHECK(near(level(), plain, 0.002f));
}
