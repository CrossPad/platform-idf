#include <catch2/catch_test_macros.hpp>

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
    a->seqs[0].bars = 4;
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
    m.pitch = "/crosspad/pitchplay/EPIANO_Rhodes/instrument.json";
    m.pitchOct = 3;
    m.pads[4] = PadMix{70, -20, 5};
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
    CHECK(b->seqs[0].bars == 4);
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
    CHECK(n.pads[4].level == 70);
    CHECK(n.pads[4].pan == -20);
    CHECK(n.pads[4].semis == 5);
    CHECK(n.pads[3].level == 100);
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
    std::vector<int16_t> pcm(100, 16000);
    SampleBuf buf{pcm.data(), 100, 1, 48000};
    SoundSet drums;
    drums.pad[0] = Sound{&buf};
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 120.0f;                               // a tick: 250 frames at 48 kHz
    beat->seqs[0].used = true;
    beat->seqs[0].bars = 1;
    beat->seqs[0].tracks[kDrums].insert(Event{96, 0, 127, 0, 0});
    beat->chain[0] = {0, 2};
    beat->chainLen = 1;
    ExportJob job;
    job.beat = beat.get();
    job.sets[kDrums] = &drums;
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

TEST_CASE("Freeze: a frozen track plays its audio in place of its hits, an edit thaws it", "[beatflow]") {
    std::vector<int16_t> pcm(100, 16000);
    SampleBuf buf{pcm.data(), 100, 1, 48000};
    SoundSet drums;
    drums.pad[0] = Sound{&buf};
    auto beat = std::make_unique<BeatData>();
    beat->bpm = 120.0f;
    beat->seqs[0].used = true;
    beat->seqs[0].bars = 1;
    beat->seqs[0].tracks[kDrums].insert(Event{96, 0, 127, 0, 0});
    ExportJob job;
    job.beat = beat.get();
    job.sets[kDrums] = &drums;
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
    player.sampler().publish(kDrums, &drums);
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
