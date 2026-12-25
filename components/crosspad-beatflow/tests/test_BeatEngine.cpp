#include <catch2/catch_test_macros.hpp>

#include "beatflow/BeatEngine.hpp"

#include <memory>
#include <vector>

using namespace beatflow;

namespace {

/* Every trigger and release the sequencer makes, in absolute frames. */
struct Recorder : ISounds {
    struct Ev { uint8_t track, id, vel; bool on; uint64_t at; };
    std::vector<Ev> ev;
    std::vector<uint64_t> clicks;
    uint64_t base = 0;     // frames rendered before the block
    void trigger(uint8_t t, uint8_t id, uint8_t vel, uint32_t off) override { ev.push_back({t, id, vel, true, base + off}); }
    void release(uint8_t t, uint8_t id, uint32_t off) override { ev.push_back({t, id, 0, false, base + off}); }
    void click(bool, uint32_t off) override { clicks.push_back(base + off); }
};

/* 120 BPM at 48 kHz: a tick is exactly 250 frames, a bar 96000. */
struct Rig {
    std::unique_ptr<BeatEngine> e = std::make_unique<BeatEngine>();
    Recorder rec;
    static constexpr uint32_t kBlock = 64;
    Rig() {
        e->setSounds(&rec);
        e->setSampleRate(48000);
        cmd(CmdType::SetBpm, 0, 0, 120.0f);
        run(1);
    }
    void cmd(CmdType t, uint8_t a = 0, uint8_t b = 0, float f = 0.0f) {
        Cmd c;
        c.type = t; c.a = a; c.b = b; c.f = f;
        REQUIRE(e->pushCmd(c));
    }
    void hit(uint8_t track, uint8_t id, uint8_t vel) { REQUIRE(e->pushHit(Hit{track, id, vel})); }
    void run(uint32_t blocks) {
        for (uint32_t i = 0; i < blocks; ++i) {
            e->process(kBlock);
            rec.base += kBlock;
        }
    }
    /// Runs until absolute frame @p frame is inside the block just rendered.
    void runTo(uint64_t frame) { while (rec.base <= frame) run(1); }
    std::vector<Recorder::Ev> ons(uint8_t track) const {
        std::vector<Recorder::Ev> out;
        for (auto& x : rec.ev) if (x.on && x.track == track) out.push_back(x);
        return out;
    }
};

constexpr uint32_t kTick = 250;            // frames, at 120 BPM / 48 kHz
constexpr uint32_t kBar = kTick * kTicksBar;
}

TEST_CASE("BeatEngine: a recorded hit plays on the next pass at its tick, not twice in its own", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::SetQuant, (uint8_t)Quant::Off);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;       // the block Record started in
    r.runTo(start + 96 * kTick);                           // beat two
    r.hit(kDrums, 3, 100);
    r.run(1);
    REQUIRE(r.ons(kDrums).size() == 1);                    // the finger, live
    r.runTo(start + 2 * kBar + 200 * kTick);               // into the second pass
    const auto ons = r.ons(kDrums);
    REQUIRE(ons.size() == 2);
    const int64_t tickAt = (int64_t)(ons[1].at - start - 2 * kBar) / kTick;
    CHECK(tickAt >= 96);
    CHECK(tickAt <= 97);
    Seq s;
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(s.tracks[kDrums].count == 1);
    CHECK(s.tracks[kDrums].ev[0].id == 3);
}

TEST_CASE("BeatEngine: quantize puts a late hit on the sixteenth", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::SetQuant, (uint8_t)Quant::Sixteenth);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.runTo(start + 29 * kTick);                           // 5 ticks past the first sixteenth
    r.hit(kDrums, 0, 90);
    r.run(1);
    Seq s;
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(s.tracks[kDrums].count == 1);
    CHECK(s.tracks[kDrums].ev[0].tick == 24);
}

TEST_CASE("BeatEngine: UNDO takes the last pass away, the passes before stay", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.runTo(start + 10 * kTick);
    r.hit(kDrums, 1, 100);
    r.runTo(start + 2 * kBar + 10 * kTick);                // the next pass
    r.hit(kDrums, 2, 100);
    r.runTo(start + 4 * kBar + 10 * kTick);                // its end: one more undo step
    CHECK(r.e->status().undoSteps == 2);
    r.cmd(CmdType::Undo);
    r.run(1);
    Seq s;
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(s.tracks[kDrums].count == 1);
    CHECK(s.tracks[kDrums].ev[0].id == 1);
    r.cmd(CmdType::Undo);
    r.run(1);
    REQUIRE(r.e->readSeq(0, s));
    CHECK(s.tracks[kDrums].count == 0);
}

TEST_CASE("BeatEngine: a queued sequence comes in at the loop's end", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::NewSeq);                                // B, a copy of A
    r.cmd(CmdType::Select, 0);
    r.cmd(CmdType::Play);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.cmd(CmdType::Queue, 1);
    r.run(2);
    CHECK(r.e->status().current == 0);
    CHECK(r.e->status().queued == 1);
    r.runTo(start + 2 * kBar + 10);
    CHECK(r.e->status().current == 1);
    CHECK(r.e->status().queued == -1);
}

TEST_CASE("BeatEngine: the chain plays each step its repeats", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::NewSeq);                                // B
    r.cmd(CmdType::SetBars, 0, 1);
    r.cmd(CmdType::SetBars, 1, 1);
    r.cmd(CmdType::ChainAdd, 0, 2);
    r.cmd(CmdType::ChainAdd, 1, 1);
    r.cmd(CmdType::Chain, 0, 1);
    r.cmd(CmdType::Play);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    std::vector<uint8_t> seen;
    for (int bar = 0; bar < 6; ++bar) {
        r.runTo(start + bar * kBar + 100);
        seen.push_back(r.e->status().current);
    }
    CHECK(seen == std::vector<uint8_t>{0, 0, 1, 0, 0, 1});
}

TEST_CASE("BeatEngine: a held bass note keeps its length and plays it back", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::SetQuant, (uint8_t)Quant::Off);
    r.cmd(CmdType::Record, kBass);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.runTo(start + 48 * kTick);
    r.hit(kBass, 36, 100);
    r.runTo(start + 96 * kTick);
    r.hit(kBass, 36, 0);
    r.run(1);
    Seq s;
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(s.tracks[kBass].count == 1);
    const Event& e = s.tracks[kBass].ev[0];
    CHECK(e.len >= 47);
    CHECK(e.len <= 49);
    r.rec.ev.clear();
    r.runTo(start + 2 * kBar + 120 * kTick);
    REQUIRE(r.rec.ev.size() == 2);
    CHECK(r.rec.ev[0].on);
    CHECK(!r.rec.ev[1].on);
    const int64_t held = (int64_t)(r.rec.ev[1].at - r.rec.ev[0].at) / kTick;
    CHECK(held >= 47);
    CHECK(held <= 49);
}

TEST_CASE("BeatEngine: a muted track is not heard, its events stay", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.runTo(start + 10 * kTick);
    r.hit(kDrums, 5, 100);
    r.cmd(CmdType::Mute, kDrums, 1);
    r.rec.ev.clear();
    r.runTo(start + 2 * kBar + 50 * kTick);
    CHECK(r.ons(kDrums).empty());
    Seq s;
    REQUIRE(r.e->readSeq(0, s));
    CHECK(s.tracks[kDrums].count == 1);
}

TEST_CASE("BeatEngine: scales put sixteen notes on the pads from the root", "[beatflow]") {
    CHECK(scaleNote(Scale::Minor, 36, 0) == 36);           // C1
    CHECK(scaleNote(Scale::Minor, 36, 2) == 39);           // Eb1
    CHECK(scaleNote(Scale::Minor, 36, 7) == 48);           // C2
    CHECK(scaleNote(Scale::Minor, 36, 15) == 62);          // D3
    CHECK(scaleNote(Scale::MinorPenta, 36, 5) == 48);
    CHECK(scaleIsRoot(Scale::Minor, 7));
    CHECK(!scaleIsRoot(Scale::Minor, 3));
}

TEST_CASE("BeatEngine: 808 and PITCH hold the same note apart", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Record, kPitch);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.hit(kBass, 60, 100);
    r.hit(kPitch, 60, 100);
    r.runTo(start + 48 * kTick);
    r.hit(kPitch, 60, 0);
    r.run(1);
    int bassOff = 0, pitchOff = 0;
    for (auto& e : r.rec.ev)
        if (!e.on) ++(e.track == kBass ? bassOff : pitchOff);
    CHECK(pitchOff == 1);
    CHECK(bassOff == 0);                                   // still under its finger
    Seq s;
    REQUIRE(r.e->readSeq(0, s));
    CHECK(s.tracks[kBass].count == 0);                     // heard, not recorded
    REQUIRE(s.tracks[kPitch].count == 1);
    CHECK(s.tracks[kPitch].ev[0].len >= 47);
}

TEST_CASE("BeatEngine: a solo of the fourth track silences the others", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Solo, kPitch, 1);
    r.run(1);
    CHECK(r.e->audible(kPitch));
    CHECK(!r.e->audible(kDrums));
    CHECK(!r.e->audible(kBass));
}

TEST_CASE("BeatEngine: edits move with the beat, not with the loop going round", "[beatflow]") {
    Rig r;
    r.hit(kDrums, 1, 100);                                 // played, not recorded
    r.cmd(CmdType::Play);
    r.run(1);
    const uint32_t before = r.e->status().edits;
    r.runTo(r.rec.base + 5 * kBar);
    r.cmd(CmdType::Stop);
    r.run(1);
    CHECK(r.e->status().edits == before);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    r.hit(kDrums, 1, 100);
    r.run(1);
    CHECK(r.e->status().edits != before);
}
