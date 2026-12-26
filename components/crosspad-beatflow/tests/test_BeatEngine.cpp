#include <catch2/catch_test_macros.hpp>

#include "beatflow/BeatEngine.hpp"

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

using namespace beatflow;

namespace {

/* Every trigger and release the sequencer makes, in absolute frames. */
struct Recorder : ISounds {
    struct Ev { uint8_t track, id, vel; bool on; uint64_t at; };
    std::vector<Ev> ev;
    std::vector<uint64_t> clicks;
    std::vector<Click> kinds;
    uint64_t base = 0;     // frames rendered before the block
    void trigger(uint8_t t, uint8_t id, uint8_t vel, uint32_t off) override { ev.push_back({t, id, vel, true, base + off}); }
    void release(uint8_t t, uint8_t id, uint32_t off) override { ev.push_back({t, id, 0, false, base + off}); }
    void click(Click k, uint32_t off) override { clicks.push_back(base + off); kinds.push_back(k); }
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
    void finger(uint8_t track, uint8_t id, uint8_t vel) { REQUIRE(e->pushHit(Hit{track, id, vel, true})); }
    void step(uint8_t track, uint16_t tick, uint8_t id, uint8_t vel, uint16_t len = 0) {
        Cmd c;
        c.type = CmdType::SetStep; c.a = track;
        c.ev.tick = tick; c.ev.id = id; c.ev.vel = vel; c.ev.len = len;
        REQUIRE(e->pushCmd(c));
        run(1);
    }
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

TEST_CASE("BeatEngine: a sequence of one bar doubles with its notes to 2, 4 and 8, and UNDO goes back", "[beatflow]") {
    Rig r;
    auto s = std::make_unique<Seq>();
    r.cmd(CmdType::SetQuant, (uint8_t)Quant::Off);
    r.cmd(CmdType::SetBars, 0, 1);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.runTo(start + 96 * kTick);
    r.hit(kDrums, 3, 100);
    r.runTo(start + 192 * kTick);
    r.hit(kDrums, 5, 90);
    r.runTo(start + 288 * kTick);
    r.cmd(CmdType::Double, 0);                             // while it records: the pass is a step of its own
    r.run(1);
    REQUIRE(r.e->readSeq(0, *s));
    CHECK(s->bars == 2);
    REQUIRE(s->tracks[kDrums].count == 4);
    r.cmd(CmdType::Record, kDrums);
    r.runTo(start + 2 * kBar + 10 * kTick);                // it went on into the new half
    const auto ons = r.ons(kDrums);
    REQUIRE(ons.size() == 4);
    CHECK((ons[2].at - start) / kTick - kTicksBar - 96 <= 1);
    CHECK(ons[2].id == 3);
    CHECK(ons[3].id == 5);
    for (int bars : {4, 8}) {
        r.cmd(CmdType::Double, 0);
        r.run(1);
        REQUIRE(r.e->readSeq(0, *s));
        CHECK(s->bars == bars);
        const EventList& l = s->tracks[kDrums];
        REQUIRE(l.count == 2 * bars);
        for (int i = 0; i < l.count; ++i) {
            CHECK(l.ev[i].tick == l.ev[i % 2].tick + i / 2 * kTicksBar);
            CHECK(l.ev[i].id == (i % 2 ? 5 : 3));
        }
    }
    const auto edits = r.e->status().undoSteps;
    r.cmd(CmdType::Double, 0);                             // eight is the longest
    r.run(1);
    CHECK(r.e->status().bars == 8);
    CHECK(r.e->status().undoSteps == edits);
    r.runTo(start + 7 * kBar + 50 * kTick);                // UNDO from the bar that goes away
    for (int bars : {4, 2, 1}) {
        r.cmd(CmdType::Undo);
        r.run(1);
        REQUIRE(r.e->readSeq(0, *s));
        CHECK(s->bars == bars);
        CHECK(s->tracks[kDrums].count == 2 * bars);
        CHECK(r.e->status().tick < bars * kTicksBar);
    }
    r.cmd(CmdType::Undo);                                  // and the pass itself
    r.run(1);
    REQUIRE(r.e->readSeq(0, *s));
    CHECK(s->tracks[kDrums].count == 0);
}

TEST_CASE("BeatEngine: a DOUBLE is not taken back over what was copied there since", "[beatflow]") {
    Rig r;
    auto s = std::make_unique<Seq>();
    r.cmd(CmdType::SetBars, 0, 1);
    r.cmd(CmdType::Double, 0);
    r.cmd(CmdType::SetBars, 1, 4);
    r.cmd(CmdType::CopySeq, 1, 0);
    r.cmd(CmdType::Undo);
    r.run(1);
    REQUIRE(r.e->readSeq(0, *s));
    CHECK(s->bars == 4);
}

TEST_CASE("Seq: doubling drops what stood past the end and refuses more than a track holds", "[beatflow]") {
    auto s = std::make_unique<Seq>();
    s->bars = 1;
    s->tracks[kDrums].insert(Event{10, 1, 100, 0, 0});
    s->tracks[kDrums].insert(Event{(uint16_t)(kTicksBar + 5), 2, 100, 0, 0});    // from a longer loop
    REQUIRE(s->doubleUp());
    REQUIRE(s->tracks[kDrums].count == 2);
    CHECK(s->tracks[kDrums].ev[1].tick == kTicksBar + 10);
    CHECK(s->tracks[kDrums].ev[1].id == 1);
    for (int i = s->tracks[kDrums].count; i <= kMaxEvents / 2; ++i)
        s->tracks[kDrums].insert(Event{(uint16_t)(i % 700), 3, 100, 0, 0});
    const uint16_t n = s->tracks[kDrums].count;
    CHECK(!s->doubleUp());
    CHECK(s->bars == 2);
    CHECK(s->tracks[kDrums].count == n);
}

TEST_CASE("BeatEngine: a held pad repeats on the grid, is recorded once a line and plays back", "[beatflow]") {
    Rig r;
    Seq s;
    r.cmd(CmdType::SetBars, 0, 1);
    r.cmd(CmdType::Repeat, kPpq / 4);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    const uint64_t start = r.rec.base - Rig::kBlock;
    r.runTo(start + 40 * kTick);                           // too late for the line at 24: waits for 48
    r.finger(kDrums, 6, 100);
    r.runTo(start + 130 * kTick);                          // 48, 72, 96, 120
    r.finger(kDrums, 6, 0);
    r.runTo(start + 200 * kTick);
    auto ons = r.ons(kDrums);
    REQUIRE(ons.size() == 4);
    for (int i = 0; i < 4; ++i) CHECK(ons[i].at == start + (48 + 24 * i) * kTick);
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(s.tracks[kDrums].count == 4);
    CHECK(s.tracks[kDrums].ev[3].tick == 120);
    // Held over the loop's end and through the next pass: the sequence's hits are not doubled.
    r.runTo(start + 362 * kTick);                          // a moment after the line at 360: on that line
    r.finger(kDrums, 6, 90);
    r.runTo(start + 2 * kBar - 10 * kTick);
    r.finger(kDrums, 6, 0);
    r.run(1);
    REQUIRE(r.e->readSeq(0, s));
    CHECK(s.tracks[kDrums].count == 16);
    ons = r.ons(kDrums);
    CHECK(ons.size() == 4 + 1 + 16);
    r.runTo(start + 3 * kBar - 10 * kTick);
    CHECK(r.ons(kDrums).size() == 4 + 1 + 16 + 16);
    r.cmd(CmdType::Undo);
    r.cmd(CmdType::Undo);
    r.cmd(CmdType::Undo);
    r.run(1);
    REQUIRE(r.e->readSeq(0, s));
    CHECK(s.tracks[kDrums].count == 0);
}

TEST_CASE("BeatEngine: note repeat runs while the beat is stopped, lets go with the finger, and ends its notes", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Repeat, kPpq / 2);
    const uint64_t at = r.rec.base;
    r.finger(kBass, 36, 100);
    r.runTo(at + 150 * kTick);                             // 0, 48, 96, 144
    r.finger(kBass, 36, 0);
    r.runTo(at + 400 * kTick);
    const auto ons = r.ons(kBass);
    REQUIRE(ons.size() == 4);
    for (int i = 0; i < 4; ++i) CHECK(ons[i].at == at + 48u * i * kTick);
    int offs = 0;
    for (const auto& x : r.rec.ev) offs += !x.on && x.track == kBass;
    CHECK(offs == 4);
    r.cmd(CmdType::Repeat, 0);                             // off: a pad plays once
    r.finger(kDrums, 1, 100);
    r.run(2000);
    CHECK(r.ons(kDrums).size() == 1);
    r.finger(kDrums, 1, 0);
}

TEST_CASE("BeatEngine: a step goes in, turns its velocity and length, goes out, and UNDO goes back", "[beatflow]") {
    Rig r;
    Seq s;
    const EventList& l = s.tracks[kBass];
    r.step(kBass, 48, 36, 100, 24);
    r.step(kBass, 48, 36, 60, 72);
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(l.count == 1);
    CHECK(l.ev[0].vel == 60);
    CHECK(l.ev[0].len == 72);
    r.step(kBass, 52, 40, 90, 24);                         // off the grid, as one played by hand
    r.step(kBass, 48, 40, 0);
    REQUIRE(r.e->readSeq(0, s));
    CHECK(l.count == 1);
    r.cmd(CmdType::Undo);
    r.run(1);
    REQUIRE(r.e->readSeq(0, s));
    REQUIRE(l.count == 2);
    CHECK(l.ev[1].tick == 52);
    r.cmd(CmdType::Undo);
    r.cmd(CmdType::Undo);                                  // the first one, its velocity turned since
    r.run(1);
    REQUIRE(r.e->readSeq(0, s));
    CHECK(l.count == 0);
    r.step(kBass, 9000, 36, 100);                          // past the end
    r.step(kBass, 0, 36, 100, 24);
    r.step(kBass, 0, 36, 0);
    r.cmd(CmdType::ClearTrack, kBass);
    r.cmd(CmdType::Undo);                                  // nothing comes back into what was cleared
    r.run(1);
    REQUIRE(r.e->readSeq(0, s));
    CHECK(l.count == 0);
}

TEST_CASE("BeatEngine: a count-in clicks its bar, then the loop starts on the one", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::SetQuant, (uint8_t)Quant::Off);
    r.cmd(CmdType::Metronome, (uint8_t)Metro::On, 0);          // the count is heard all the same
    r.cmd(CmdType::Metronome, (uint8_t)Metro::CountIn, 1);
    r.step(kDrums, 0, 5, 90);
    const uint64_t start = r.rec.base;
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    CHECK(r.e->status().countIn == 4);
    CHECK(r.e->status().playing);
    r.runTo(start + kBar / 2);
    CHECK(r.e->status().countIn == 2);
    CHECK(r.e->status().tick == 0);
    r.hit(kDrums, 1, 100);                                     // heard, too early to be meant for the loop
    r.runTo(start + kBar - 10 * kTick);
    r.hit(kDrums, 2, 100);                                     // a little before the one: on it
    r.runTo(start + kBar + 100);
    CHECK(r.e->status().countIn == 0);
    REQUIRE(r.rec.clicks.size() == 4);
    for (int i = 0; i < 4; ++i) CHECK(r.rec.clicks[(size_t)i] == start + (uint64_t)i * kBar / 4);
    CHECK(r.rec.kinds[0] == Click::Bar);
    CHECK(r.rec.kinds[1] == Click::Beat);
    const auto on = r.ons(kDrums);
    REQUIRE(on.size() == 3);
    CHECK(on[2].id == 5);
    CHECK(on[2].at == start + kBar);
    Seq q;
    r.e->readSeq(0, q);
    REQUIRE(q.tracks[kDrums].count == 2);
    for (int i = 0; i < 2; ++i) CHECK(q.tracks[kDrums].ev[i].tick == 0);
    CHECK(q.tracks[kDrums].ev[0].id + q.tracks[kDrums].ev[1].id == 7);
    // Into REC while it plays, and PLAY: no count.
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    r.cmd(CmdType::Record, kSample);
    r.run(1);
    CHECK(r.e->status().countIn == 0);
    r.cmd(CmdType::Stop);
    r.cmd(CmdType::Play);
    r.run(1);
    CHECK(r.e->status().countIn == 0);
}

TEST_CASE("BeatEngine: REC again while it counts, STOP, and a tempo change", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Metronome, (uint8_t)Metro::CountIn, 2);
    r.cmd(CmdType::Record, kDrums);
    r.run(10);
    CHECK(r.e->status().countIn == 8);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    CHECK(!r.e->status().playing);
    CHECK(r.e->status().rec == -1);
    r.cmd(CmdType::Record, kDrums);
    r.run(1);
    r.cmd(CmdType::Stop);
    r.run(1);
    CHECK(r.e->status().countIn == 0);
    r.rec.clicks.clear();
    const uint64_t start = r.rec.base;
    r.cmd(CmdType::Record, kDrums);
    r.runTo(start + kBar);                                     // half way
    r.cmd(CmdType::SetBpm, 0, 0, 240.0f);                      // the other half in half the time
    r.runTo(start + kBar + kBar / 2 + 3 * Rig::kBlock);
    CHECK(r.e->status().countIn == 0);
    CHECK(r.rec.clicks.size() == 9);                           // eight, and the loop's own first
}

TEST_CASE("BeatEngine: the metronome in PLAY, and between the beats", "[beatflow]") {
    Rig r;
    r.cmd(CmdType::Play);
    r.runTo(kBar);
    CHECK(r.rec.clicks.empty());
    r.cmd(CmdType::Stop);
    r.cmd(CmdType::Metronome, (uint8_t)Metro::Always, 1);
    r.cmd(CmdType::Metronome, (uint8_t)Metro::Division, 4);
    r.cmd(CmdType::Play);
    const uint64_t start = r.rec.base;
    r.runTo(start + kBar - Rig::kBlock);
    REQUIRE(r.rec.clicks.size() == 16);
    for (int i = 0; i < 16; ++i) {
        CHECK(r.rec.clicks[(size_t)i] == start + (uint64_t)i * kBar / 16);
        CHECK(r.rec.kinds[(size_t)i] == (i % 4 ? Click::Between : i ? Click::Beat : Click::Bar));
    }
}

TEST_CASE("BeatEngine: a Load of nothing is a new beat at the tempo there was, and Loads are counted", "[beatflow]") {
    Rig r;
    const uint32_t before = r.e->status().loads;
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 90.0f;
    beat->seqs[0].used = beat->seqs[1].used = true;
    beat->seqs[0].tracks[kDrums].insert(Event{0, 0, 100, 0, 0});
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = beat.get();
    REQUIRE(r.e->pushCmd(c));
    r.run(1);
    CHECK(r.e->status().loads == before + 1);
    beat.reset();                          // read: it can go
    r.cmd(CmdType::Play);
    r.run(2);
    CHECK(r.ons(kDrums).size() == 1);
    r.cmd(CmdType::Stop);
    c.ptr = nullptr;
    REQUIRE(r.e->pushCmd(c));
    r.run(1);
    CHECK(r.e->status().loads == before + 2);
    CHECK(r.e->status().bpm == 90.0f);
    CHECK(r.e->status().current == 0);
    auto s = std::make_unique<Seq>();
    r.e->readSeq(0, *s);
    CHECK(s->used);
    CHECK(s->empty());
    BeatEngine::SeqInfo info;
    r.e->readSeqInfo(1, info);
    CHECK_FALSE(info.used);
}

TEST_CASE("BeatEngine: what is read while the render writes is whole, never a beat of nothing", "[beatflow]") {
    auto engine = std::make_unique<BeatEngine>();
    engine->setSampleRate(48000);
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 120.0f;
    beat->chainLen = 3;
    for (auto& s : beat->seqs) {
        s.used = true;
        s.bars = 4;
        for (uint16_t t = 0; t < 64; ++t) s.tracks[kDrums].insert(Event{(uint16_t)(t * 24), 1, 100, 0, 0});
    }
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = beat.get();
    REQUIRE(engine->pushCmd(c));
    engine->process(64);
    std::atomic<bool> over{false};
    std::thread render([&] {
        while (!over) {
            engine->pushCmd(c);
            engine->process(64);
        }
    });
    auto got = std::make_unique<BeatData>();
    auto seq = std::make_unique<Seq>();
    int bad = 0;
    for (int i = 0; i < 400; ++i) {
        *got = BeatData{};
        *seq = Seq{};
        engine->readBeat(*got);
        engine->readSeq(5, *seq);
        bad += engine->status().bpm != 120.0f || got->bpm != 120.0f || got->chainLen != 3 || got->seqs[7].tracks[kDrums].count != 64 ||
               seq->tracks[kDrums].count != 64;
    }
    over = true;
    render.join();
    CHECK(bad == 0);
}
