#include <catch2/catch_test_macros.hpp>

#include "StudioRig.hpp"
#include "beatflow/BeatFile.hpp"
#include "beatflow/Chop.hpp"
#include "beatflow/Export.hpp"

#include <cstdio>
#include <cstdlib>
#include "beatflow/BeatPlayer.hpp"
#include <memory>
#include <string>
#include <vector>

using namespace beatflow;

namespace {
std::string tmpPath(const char* name) {
    const char* dir = std::getenv("TMPDIR");
    return std::string(dir ? dir : "/tmp") + "/" + name;
}
}

TEST_CASE("BeatFile: a beat comes back as it was saved", "[beatflow]") {
    auto a = std::make_unique<BeatData>();
    a->bpm = 93.5f;
    a->swing = 30;
    a->quant = Quant::SixteenthT;
    a->seqs[0].used = true;
    std::snprintf(a->seqs[0].name, sizeof a->seqs[0].name, "ZWROTKA \"1\"");
    a->seqs[0].bars = 8;
    a->seqs[2].used = true;
    a->seqs[2].bars = 1;
    a->seqs[0].tracks[kDrums].insert(Event{0, 0, 100, 0, 0});
    a->seqs[0].tracks[kDrums].insert(Event{96, 1, 90, 0, 0});
    a->seqs[2].tracks[kBass].insert(Event{48, 36, 110, 24, 0});
    a->seqs[0].tracks[kPitch].insert(Event{24, 63, 80, 96, 0});
    a->chain[0] = {0, 2};
    a->chain[1] = {2, 1};
    a->chainLen = 2;
    BeatMeta m;
    m.name = "MY BEAT";
    m.kit = "/crosspad/kits/SP/kit.json";
    m.bass = "/crosspad/kits/808/kit.json";
    m.hasSample = true;
    m.sampleFrom = "/sdcard/crosspad/recordings/take_1.wav";
    m.chopMode = ChopMode::Auto;
    chopEqual(64000, 8, m.slices);
    m.scale = Scale::Dorian;
    m.root = 38;
    m.level[1] = 55;
    m.level[3] = 70;
    m.sound[0].eq[kBass][kEqLow] = 7;
    m.sound[0].eq[kPitch][kEqHigh] = -12;
    m.pitch = "/crosspad/pitchplay/EPIANO_Rhodes/instrument.json";
    m.pitchOct = 3;
    m.sound[0].pads[4] = PadMix{70, -20, 5};
    m.sound[0].edit[2].trim = m.sound[0].edit[2].fx = m.sound[0].edit[2].reverse = m.sound[0].edit[2].norm = true;
    m.sound[0].edit[2].start = 4410;
    m.sound[0].edit[2].hp = 160;
    m.sound[0].edit[2].choke = 3;
    m.sound[0].slice[5].edit.trim = m.sound[0].slice[5].edit.fx = true;
    m.sound[0].slice[5].edit.end = 2000;
    m.sound[0].slice[5].edit.lp = 4000;
    m.sound[0].slice[5].mix = PadMix{60, 25, -7};
    m.sound[0].slice[7].mix.level = 80;             // its place in the mix alone
    m.sound[0].tone.v[kToneDrive] = 35;
    m.sound[0].tone.v[kTonePitch] = -12;
    m.sound[0].tone.v[kToneTremolo] = 80;
    m.sound[0].sliceTones.own = 1u << 5 | 1u << 9;     // the second: the original
    m.sound[0].sliceTones.tone[5].v[kToneCrush] = 45;
    m.sound[0].sliceTones.tone[5].v[kToneLow] = -6;
    m.ownPads = 1u << 4;
    m.padName[4] = "TAKE \"7\"";
    m.master.knob[kPress] = 88;
    m.master.on = false;

    const std::string json = beatJson(*a, m);
    const std::string bin = tmpPath("bf_seq.bin");
    std::FILE* f = std::fopen(bin.c_str(), "wb");
    REQUIRE(f);
    REQUIRE(writeSeqBin(f, *a));
    std::fclose(f);

    auto b = std::make_unique<BeatData>();
    BeatMeta n;
    std::string why;
    REQUIRE(parseBeatJson(json, *b, n, &why));
    f = std::fopen(bin.c_str(), "rb");
    REQUIRE(f);
    REQUIRE(readSeqBin(f, *b));
    std::fclose(f);

    CHECK(b->bpm == 93.5f);
    CHECK(b->swing == 30);
    CHECK(b->quant == Quant::SixteenthT);
    CHECK(std::string(b->seqs[0].name) == "ZWROTKA \"1\"");
    CHECK(n.sound[0].eq[kBass][kEqLow] == 7);
    CHECK(n.sound[0].eq[kPitch][kEqHigh] == -12);
    CHECK(n.sound[0].eq[kDrums][kEqMid] == 0);
    CHECK(b->seqs[0].bars == 8);
    CHECK(b->seqs[2].used);
    CHECK(!b->seqs[1].used);
    REQUIRE(b->seqs[0].tracks[kDrums].count == 2);
    CHECK(b->seqs[0].tracks[kDrums].ev[1].tick == 96);
    REQUIRE(b->seqs[2].tracks[kBass].count == 1);
    CHECK(b->seqs[2].tracks[kBass].ev[0].len == 24);
    CHECK(b->chainLen == 2);
    CHECK(b->chain[0].repeats == 2);
    CHECK(n.name == "MY BEAT");
    CHECK(n.kit == m.kit);
    CHECK(n.bass == m.bass);
    CHECK(n.hasSample);
    CHECK(n.chopMode == ChopMode::Auto);
    CHECK(n.slices.count == 8);
    CHECK(n.slices.start[3] == m.slices.start[3]);
    CHECK(n.slices.end == 64000);
    CHECK(n.scale == Scale::Dorian);
    CHECK(n.root == 38);
    CHECK(n.level[1] == 55);
    CHECK(n.level[3] == 70);
    CHECK(n.pitch == m.pitch);
    CHECK(n.pitchOct == 3);
    CHECK(n.sound[0].pads[4].level == 70);
    CHECK(n.sound[0].pads[4].pan == -20);
    CHECK(n.sound[0].pads[4].semis == 5);
    CHECK(n.sound[0].slice[5].edit.trim);
    CHECK(n.sound[0].slice[5].edit.start == 0);
    CHECK(n.sound[0].slice[5].edit.end == 2000);
    CHECK(n.sound[0].slice[5].edit.lp == 4000);
    CHECK(n.sound[0].slice[5].edit.choke == -1);
    CHECK(n.sound[0].slice[5].mix.level == 60);
    CHECK(n.sound[0].slice[5].mix.pan == 25);
    CHECK(n.sound[0].slice[5].mix.semis == -7);
    CHECK(n.sound[0].slice[7].mix.level == 80);
    CHECK_FALSE(n.sound[0].slice[7].edit.any());
    CHECK_FALSE(n.sound[0].slice[0].any());
    CHECK(n.sound[0].tone == m.sound[0].tone);
    CHECK(!n.spaceIn);
    CHECK(n.sound[0].sliceTones.own == m.sound[0].sliceTones.own);
    CHECK(n.sound[0].sliceTones.of(5, n.sound[0].tone) == m.sound[0].sliceTones.tone[5]);
    CHECK_FALSE(n.sound[0].sliceTones.of(9, n.sound[0].tone).any());
    CHECK(n.sound[0].sliceTones.of(0, n.sound[0].tone) == m.sound[0].tone);
    CHECK_FALSE(n.sound[0].slice[9].any());
    CHECK(n.sound[0].edit[2].trim);
    CHECK(n.sound[0].edit[2].start == 4410);
    CHECK(n.sound[0].edit[2].end == 0);
    CHECK(n.sound[0].edit[2].fx);
    CHECK(n.sound[0].edit[2].hp == 160);
    CHECK(n.sound[0].edit[2].lp == 0);
    CHECK(n.sound[0].edit[2].reverse);
    CHECK(n.sound[0].edit[2].norm);
    CHECK(n.sound[0].edit[2].choke == 3);
    CHECK_FALSE(n.sound[0].edit[3].any());
    CHECK(n.sound[0].pads[3].level == 100);
    CHECK(n.ownPads == 1u << 4);
    CHECK(n.padName[4] == "TAKE \"7\"");
    CHECK(n.master.knob[kPress] == 88);
    CHECK(!n.master.on);
    REQUIRE(b->seqs[0].tracks[kPitch].count == 1);
    CHECK(b->seqs[0].tracks[kPitch].ev[0].id == 63);
    CHECK(beatFolderName("my beat 2!") == "MY_BEAT_2");
}

TEST_CASE("BeatFile: a beat of three tracks opens with PITCH empty", "[beatflow]") {
    const std::string bin = tmpPath("bf_old.bin");
    std::FILE* f = std::fopen(bin.c_str(), "wb");
    REQUIRE(f);
    const uint8_t hdr[8] = {'B', 'F', 'S', 'Q', 1, 1, 3, 0};
    std::fwrite(hdr, 1, 8, f);
    const uint8_t none[2] = {0, 0}, one[2] = {1, 0}, ev[8] = {48, 0, 36, 110, 24, 0, 0, 0};
    std::fwrite(none, 1, 2, f);
    std::fwrite(none, 1, 2, f);
    std::fwrite(one, 1, 2, f);
    std::fwrite(ev, 1, 8, f);
    std::fclose(f);
    auto b = std::make_unique<BeatData>();
    f = std::fopen(bin.c_str(), "rb");
    REQUIRE(f);
    REQUIRE(readSeqBin(f, *b));
    std::fclose(f);
    REQUIRE(b->seqs[0].tracks[kBass].count == 1);
    CHECK(b->seqs[0].tracks[kBass].ev[0].id == 36);
    CHECK(b->seqs[0].tracks[kPitch].count == 0);
    BeatMeta m;
    REQUIRE(parseBeatJson("{\"format\": \"crosspad-beatflow\", \"mix\": [50, 60, 70]}", *b, m));
    CHECK(m.level[2] == 70);
    CHECK(m.level[3] == 80);
    CHECK(m.pitchOct == 2);
}

TEST_CASE("BeatFile: each sequence keeps its own sound, said once where two are alike", "[beatflow]") {
    auto a = std::make_unique<BeatData>(), b = std::make_unique<BeatData>();
    for (int s : {1, 2, 3, 5}) a->seqs[s].used = true;           // the first there is: B
    BeatMeta m, n;
    m.hasSample = true;
    chopEqual(64000, 8, m.slices);
    m.sound[1].tone.v[kToneSpace] = 40;
    m.sound[1].pads[3].level = 60;
    m.ownPads = 1u << 3;
    m.padName[3] = "SNAP";
    SeqSound& c = m.sound[2];
    c.eq[kSample][kEqLow] = -6;
    c.pads[0].semis = 3;
    c.edit[7].fx = c.edit[7].reverse = true;
    c.slice[2].mix.pan = 30;
    c.sliceTones.own = 1u << 4;
    c.sliceTones.tone[4].v[kToneCrush] = 50;
    m.sound[3] = m.sound[1];
    m.sound[5] = c;
    const std::string json = beatJson(*a, m);
    CHECK(json.find("\"seq\": 2, \"eq\"") != std::string::npos);
    CHECK(json.find("\"seq\": 3") == std::string::npos);
    CHECK(json.find("\"seq\": 5, \"as\": 2") != std::string::npos);
    REQUIRE(parseBeatJson(json, *b, n));
    CHECK(n.padName[3] == "SNAP");
    CHECK(beatJson(*b, n) == json);
    for (int s : {1, 3}) {
        CHECK(n.sound[s].tone == m.sound[1].tone);
        CHECK(n.sound[s].pads[3].level == 60);
        CHECK(n.sound[s].eq[kSample][kEqLow] == 0);
    }
    for (int s : {2, 5}) {
        CHECK_FALSE(n.sound[s].tone.any());
        CHECK(n.sound[s].eq[kSample][kEqLow] == -6);
        CHECK(n.sound[s].pads[0].semis == 3);
        CHECK(n.sound[s].pads[3].level == 100);
        CHECK(n.sound[s].edit[7].reverse);
        CHECK(n.sound[s].slice[2].mix.pan == 30);
        CHECK(n.sound[s].sliceTones.tone[4].v[kToneCrush] == 50);
    }
    // A beat of before: what it has is every sequence's.
    REQUIRE(parseBeatJson("{\"format\": \"crosspad-beatflow\", \"eq\": [[5, 0, 0]], \"tone\": [20], \"slice_edit\": [{\"slice\": 1, \"level\": 50}]}", *b, n));
    for (int s = 0; s < kSeqs; ++s) {
        CHECK(n.sound[s].eq[0][kEqLow] == 5);
        CHECK(n.sound[s].tone.v[kToneDrive] == 20);
        CHECK(n.sound[s].slice[1].mix.level == 50);
    }
}

TEST_CASE("Chop: AUTO cuts where the hits are", "[beatflow]") {
    std::vector<int16_t> pcm(48000, 0);
    const uint32_t hits[] = {0, 6000, 18000, 30000};
    for (uint32_t h : hits)
        for (uint32_t i = 0; i < 3000; ++i) pcm[h + i] = (int16_t)(20000 * (i % 2 ? 1 : -1) * (3000 - i) / 3000);
    SampleBuf buf{pcm.data(), 48000, 1, 48000};
    Slices s;
    chopAuto(peaksOf(buf), s);
    REQUIRE(s.count == 4);
    for (int i = 0; i < 4; ++i) CHECK(std::abs((int)s.start[i] - (int)hits[i]) <= 256);
    moveCut(s, 1, -100000);
    CHECK(s.start[1] == s.start[0] + 64);
}

TEST_CASE("Export: the chain once and a second of tail, the hits where they belong", "[beatflow]") {
    StudioRig rig;
    rig.src.rate = 48000;
    TrackSounds drums;
    drums.store = &rig.store[kDrums];
    drums.pad[0] = rig.pad(kDrums, 0, rig.sound(std::vector<int16_t>(100, 16000)), 0, 0);
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 120.0f;                               // a tick: 250 frames at 48 kHz
    beat->seqs[0].used = true;
    beat->seqs[0].bars = 1;
    beat->seqs[0].tracks[kDrums].insert(Event{96, 0, 127, 0, 0});
    beat->chain[0] = {0, 2};
    beat->chainLen = 1;
    ExportJob job;
    job.beat = beat.get();
    job.sounds[kDrums] = &drums;
    job.pool = &rig.pool;
    job.level[kDrums] = 1.0f;
    job.rate = 48000;
    CHECK(exportFrames(job) == 2 * 96000 + 48000);
    const std::string path = tmpPath("bf_export.wav");
    std::string why;
    REQUIRE(exportBeat(job, path.c_str(), nullptr, nullptr, &why));
    std::FILE* f = std::fopen(path.c_str(), "rb");
    REQUIRE(f);
    std::vector<int16_t> wav((2 * 96000 + 48000) * 2);
    std::fseek(f, 44, SEEK_SET);
    REQUIRE(std::fread(wav.data(), 2, wav.size(), f) == wav.size());
    std::fclose(f);
    std::vector<uint32_t> onsets;
    for (uint32_t i = 1; i < wav.size() / 2; ++i)
        if (wav[2 * i] != 0 && wav[2 * (i - 1)] == 0) onsets.push_back(i);
    REQUIRE(onsets.size() == 2);
    CHECK(onsets[0] == 24000);
    CHECK(onsets[1] == 96000 + 24000);
}

TEST_CASE("Export: a chain changes sounds on the frame its next sequence begins", "[beatflow]") {
    StudioRig rig;
    rig.src.rate = 48000;
    // Pad 1: a long +8000 in A, a short -8000 in B; B's mix is another too.
    rig.pad(kDrums, 0, rig.sound(std::vector<int16_t>(100, 8000)), 0, 0);
    REQUIRE(rig.s.own(1));
    crosspad::KitPad other;
    const std::string low = rig.sound(std::vector<int16_t>(100, -8000));
    other.layers[0] = {rig.store[kDrums].load(low.c_str(), 32768, 0, 0), 0, 0};
    other.layerCount = 1;
    rig.s.setPad(kDrums, 0, other, 1);
    TrackSounds drums;
    drums.store = &rig.store[kDrums];
    drums.pads = &rig.s;
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 125.0f;                               // a bar of 92160 frames: within a block of 512 and of 256
    for (int s : {0, 1}) {
        beat->seqs[s].used = true;
        beat->seqs[s].bars = 1;
        beat->seqs[s].tracks[kDrums].insert(Event{0, 0, 127, 0, 0});
    }
    beat->chain[0] = {0, 1};
    beat->chain[1] = {1, 1};
    beat->chain[2] = {0, 1};
    beat->chainLen = 3;
    ExportJob job;
    job.beat = beat.get();
    job.sounds[kDrums] = &drums;
    job.pool = &rig.pool;
    job.level[kDrums] = 1.0f;
    job.rate = 47999;                                 // so a loop's end falls inside a block
    job.look[1].pads[0].level = 50;
    job.master.on = false;
    const std::string path = tmpPath("bf_chain.wav");
    std::string why;
    REQUIRE(exportBeat(job, path.c_str(), nullptr, nullptr, &why));
    std::FILE* f = std::fopen(path.c_str(), "rb");
    REQUIRE(f);
    std::vector<int16_t> wav((size_t)exportFrames(job) * 2);
    std::fseek(f, 44, SEEK_SET);
    REQUIRE(std::fread(wav.data(), 2, wav.size(), f) == wav.size());
    std::fclose(f);
    const uint32_t loop = (exportFrames(job) - job.rate) / 3;
    REQUIRE(loop % 256 != 0);
    auto at = [&](uint32_t frame) { return (int)wav[2 * (size_t)frame]; };
    const int a = at(50), b = at(loop + 50);
    CHECK(a > 4000);
    CHECK(std::abs(b + a / 2) < 40);                  // the other way, half as loud
    CHECK(std::abs(at(2 * loop + 50) - a) < 40);
    CHECK(at(loop - 1) == 0);
    CHECK(at(loop + 1) < 0);
    CHECK(at(2 * loop - 1) == 0);
    CHECK(at(2 * loop + 1) > 0);
}

TEST_CASE("Freeze: a frozen track plays its audio in place of its hits, an edit thaws it", "[beatflow]") {
    StudioRig rig;
    rig.src.rate = 48000;
    TrackSounds drums;
    drums.store = &rig.store[kDrums];
    drums.pad[0] = rig.pad(kDrums, 0, rig.sound(std::vector<int16_t>(100, 16000)), 0, 0);
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 120.0f;
    beat->seqs[0].used = true;
    beat->seqs[0].bars = 1;
    beat->seqs[0].tracks[kDrums].insert(Event{96, 0, 127, 0, 0});
    ExportJob job;
    job.beat = beat.get();
    job.sounds[kDrums] = &drums;
    job.pool = &rig.pool;
    job.rate = 48000;
    const Allocator heap{[](size_t n) { return std::malloc(n); }, [](void* p) { std::free(p); }};
    FrozenAudio fz;
    std::string why;
    REQUIRE(renderFreeze(job, kDrums, fz, heap, &why));
    REQUIRE(fz.frames == 96000);
    CHECK(fz.pcm[2 * 23999] == 0);
    CHECK(fz.pcm[2 * 24050] > 0);

    // Played back: the engine streams it and the sampler is idle.
    auto engine = std::make_unique<BeatEngine>();
    BeatPlayer player(*engine);
    player.setRate(48000);
    player.setLevel(kDrums, 1.0f);
    player.sampler().setCard(&rig.pool);
    player.sampler().load(kDrums, drums);
    auto push = [&](CmdType t, uint8_t a = 0, const void* ptr = nullptr) {
        Cmd c;
        c.type = t;
        c.a = a;
        c.ptr = ptr;
        REQUIRE(engine->pushCmd(c));
    };
    push(CmdType::Load, 0, beat.get());
    push(CmdType::Freeze, kDrums, &fz);
    push(CmdType::Play);
    std::vector<float> out(512 * 2);
    float peak = 0;
    for (int b = 0; b < 60; ++b) {   // past tick 96 (frame 24000)
        std::fill(out.begin(), out.end(), 0.0f);
        player.render(out.data(), 512);
        for (float x : out) peak = std::max(peak, x);
        CHECK(player.sampler().active() == 0);
    }
    CHECK(peak > 0.4f);
    CHECK(engine->status().frozenLive[kDrums]);
    push(CmdType::ClearPad, kDrums, nullptr);
    player.render(out.data(), 64);
    CHECK(engine->status().frozen[kDrums] == nullptr);
    std::free(const_cast<int16_t*>(fz.pcm));
}

TEST_CASE("SPACE: only the slice that sends rings, over the next one too, live, exported and frozen", "[beatflow]") {
    constexpr uint32_t kBar = 96000;                   // 48 kHz, 120 bpm
    StudioRig rig;
    rig.src.rate = 48000;
    TrackSounds slices;
    slices.store = &rig.store[kSample];
    for (uint8_t p = 0; p < 2; ++p) {
        std::vector<int16_t> hit(4800);
        for (size_t i = 0; i < hit.size(); ++i) hit[i] = (int16_t)(12000.0 * std::sin(0.03 * (p + 1) * (double)i));
        slices.pad[p] = rig.pad(kSample, p, rig.sound(hit), 0, 0, 1);
    }
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 120.0f;
    beat->seqs[0].used = true;
    beat->seqs[0].bars = 1;
    beat->seqs[0].tracks[kSample].insert(Event{0, 0, 127, 0, 0});
    beat->seqs[0].tracks[kSample].insert(Event{192, 1, 127, 0, 0});    // frame 48000
    const Allocator heap{[](size_t n) { return std::malloc(n); }, [](void* p) { std::free(p); }};
    ExportJob job;
    job.beat = beat.get();
    job.sounds[kSample] = &slices;
    job.pool = &rig.pool;
    job.rate = 48000;
    auto frozen = [&](uint8_t a, uint8_t b) {
        job.look[0].space[0] = a;
        job.look[0].space[1] = b;
        FrozenAudio fz;
        std::string why;
        REQUIRE(renderFreeze(job, kSample, fz, heap, &why));
        REQUIRE(fz.frames == kBar);
        std::vector<int16_t> pcm(fz.pcm, fz.pcm + 2 * (size_t)kBar);
        std::free(const_cast<int16_t*>(fz.pcm));
        return pcm;
    };
    auto level = [](const std::vector<int16_t>& d, uint32_t from, uint32_t to) {
        double e = 0;
        for (uint32_t i = 2 * from; i < 2 * to; ++i) e += (double)d[i] * d[i];
        return std::sqrt(e / (2.0 * (to - from)));
    };
    const auto dry = frozen(0, 0), first = frozen(40, 0), second = frozen(0, 40), both = frozen(40, 40);
    CHECK(level(dry, 8000, 47000) == 0);
    CHECK(level(first, 8000, 20000) > 30);             // the first rings on after its end
    CHECK(level(first, 8000, 20000) > 4 * level(second, 8000, 20000));
    CHECK(level(second, 56000, 68000) > 4 * level(first, 56000, 68000));
    CHECK(std::fabs(level(both, 8000, 20000) / level(first, 8000, 20000) - 1) < 0.2);

    // Over the next one: a long tail under a slice that sends nothing.
    const auto hall = frozen(100, 0);
    std::vector<int16_t> under(hall.size());
    for (size_t i = 0; i < under.size(); ++i) under[i] = (int16_t)(hall[i] - dry[i]);
    CHECK(level(under, 48500, 52000) > 20);
    CHECK(level(under, 53000, 60000) < level(under, 40000, 47000));   // and it adds nothing to it

    // Played back frozen it is as rendered: its reverb is not put on it again.
    job.look[0].space[0] = job.look[0].space[1] = 100;
    FrozenAudio fz;
    std::string why;
    REQUIRE(renderFreeze(job, kSample, fz, heap, &why));
    auto engine = std::make_unique<BeatEngine>();
    BeatPlayer player(*engine);
    player.setRate(48000);
    player.setLevel(kSample, 1.0f);
    player.master().set(MasterSettings{{}, false});
    player.sampler().setCard(&rig.pool);
    player.sampler().load(kSample, slices);
    REQUIRE(player.enableSpace());
    player.setSpace(job.look[0].space);
    auto push = [&](CmdType t, uint8_t a = 0, const void* ptr = nullptr) {
        Cmd c;
        c.type = t;
        c.a = a;
        c.ptr = ptr;
        REQUIRE(engine->pushCmd(c));
    };
    push(CmdType::Load, 0, beat.get());
    push(CmdType::Freeze, kSample, &fz);
    push(CmdType::Play);
    std::vector<float> out(512);
    double off = 0;
    for (uint32_t at = 0; at + 256 <= kBar; at += 256) {
        std::fill(out.begin(), out.end(), 0.0f);
        player.render(out.data(), 256);
        for (size_t i = 0; i < 512; ++i) off = std::max(off, std::fabs((double)out[i] - fz.pcm[2 * (size_t)at + i] / 32768.0));
    }
    CHECK(off < 0.002);
    std::free(const_cast<int16_t*>(fz.pcm));
}
