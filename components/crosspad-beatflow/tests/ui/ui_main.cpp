// SPDX-License-Identifier: GPL-3.0-or-later
/* A player's way through Beat Flow, on the app itself, by the panel, the
 * encoder and the pads: drums, takes to pads and to SLICER, cuts by hand, an
 * 808, a melody, the mix, the master and its effects, the beat saved by itself
 * and opened again. */
#include "../../src/BeatFlowApp.cpp"

#include "fw_fake_service.h"
#include "gui_test_platform.h"
#include "lvgl_headless.h"

#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/kit/PortableKitLoader.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fsys = std::filesystem;

namespace {
int g_failed = 0;
#define CHECK(x) do { if (!(x)) { ++g_failed; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

struct Audio : crosspad::IAudioModule {
    crosspad::AudioModuleConfig cfg;
    crosspad::IAudioNode* node = nullptr;
    bool setup(const crosspad::AudioModuleConfig& c) override { cfg = c; return true; }
    void process() override {}
    const crosspad::AudioModuleConfig& getConfig() const override { return cfg; }
    void addNode(crosspad::IAudioNode* n) override { node = n; n->onPrepare(64, 44100); }
    void removeNode(crosspad::IAudioNode*) override {}
    size_t nodeCount() const override { return node ? 1 : 0; }
    crosspad::IAudioNode* getNode(size_t) const override { return node; }
    crosspad::IAudioStream* getOutputStream(uint8_t) override { return nullptr; }
} g_audio;

struct Gain : crosspad::IInputGain {
    float db[2] = {24.0f, 0.0f};
    int inputs() const override { return 2; }
    const char* channelName(int) const override { return ""; }
    float gainDb(int i) const override { return db[i]; }
    bool setGainDb(int i, float v) override { db[i] = v; return true; }
    float maxDb() const override { return 48.0f; }
    float stepDb() const override { return 3.0f; }
} g_gain;

/// The Recorder's side: a take is a file already on the card.
struct Tools : crosspad::ISampleTools {
    crosspad::RecInput in = crosspad::RecInput::Mic;
    crosspad::RecStatus st;
    std::string take;
    int selected = 0, released = 0, previews = 0;
    bool selectInput(crosspad::RecInput i) override { in = i; ++selected; return true; }
    crosspad::RecInput input() const override { return in; }
    void peaks(float& l, float& r) override { l = 0.62f; r = 0.4f; }
    bool startRecording() override { st = {}; st.recording = true; return true; }
    void stopRecording() override { st.recording = false; st.file = take; }
    crosspad::RecStatus recStatus() override { return st; }
    void releaseInput() override { ++released; }
    bool requestRecordings() override { return false; }
    std::vector<std::string> recordings() override { return {}; }
    bool requestOverview(const std::string&, uint32_t, uint32_t, uint16_t) override { return false; }
    crosspad::WaveOverview overview() override { return {}; }
    bool requestSaveRegion(const std::string&, uint32_t, uint32_t) override { return false; }
    bool requestExportKit(const crosspad::SliceKit&) override { return false; }
    crosspad::ToolJob job() const override { return crosspad::ToolJob::Idle; }
    std::string jobResult() override { return {}; }
    uint8_t jobProgress() const override { return 0; }
    bool preview(const std::string&, uint32_t, uint32_t, bool) override { ++previews; return true; }
    void stopPreview() override {}
    bool previewing() const override { return false; }
    uint32_t previewFrame() const override { return 0; }
    void setHandoff(const std::string&, uint32_t, uint32_t) override {}
    bool takeHandoff(std::string&, uint32_t&, uint32_t&) override { return false; }
} g_tools;

void wav(const fsys::path& p, float hz, float seconds, float decay, int bumps = 1) {
    fsys::create_directories(p.parent_path());
    std::vector<int16_t> d((size_t)(44100 * seconds));
    for (size_t i = 0; i < d.size(); ++i) {
        const float t = (float)i / 44100.0f, seg = seconds / bumps, local = std::fmod(t, seg);
        d[i] = (int16_t)(20000 * std::sin(6.2832f * hz * t) * std::exp(-local * decay));
    }
    SampleBuf b;
    b.data = d.data();
    b.frames = (uint32_t)d.size();
    if (!writeWav(p.string().c_str(), b)) std::abort();
}

void text(const fsys::path& p, const std::string& s) {
    fsys::create_directories(p.parent_path());
    std::ofstream(p) << s;
}

void instrument(const fsys::path& sd, const char* dir, int root, float hz) {
    const fsys::path d = sd / "crosspad/pitchplay" / dir;
    wav(d / "SAMPLES/s.wav", hz, 1.5f, 1.5f);
    text(d / "instrument.json", std::string("{\"name\":\"") + dir + "\",\"engine\":\"pitched\",\"instrument\":{\"zones\":[{\"sample\":\"SAMPLES/s.wav\",\"root\":" +
                                    std::to_string(root) + ",\"loop_start\":22050,\"loop_end\":44100,\"loop_xfade\":2000}],\"base_note\":36,\"release_ms\":120}}");
}

void kit(const fsys::path& dir, const char* name, const char* extra, bool slice) {
    std::string pads;
    for (int p = 0; p < 16; ++p) {
        const std::string file = slice ? "SAMPLES/loop.wav" : "SAMPLES/" + std::to_string(p + 1) + ".wav";
        if (!slice) wav(dir / file, 80.0f + 60.0f * p, 0.3f, 14.0f);
        pads += std::string(p ? "," : "") + "{\"note\":" + std::to_string(p) + ",\"volume\":100,\"pan\":0,\"samples\":[{\"sample\":\"" + file + "\"" +
                (slice ? ",\"start\":" + std::to_string(p * 5000) + ",\"end\":" + std::to_string((p + 1) * 5000) : "") + "}]}";
    }
    if (slice) wav(dir / "SAMPLES/loop.wav", 330, 2.0f, 9.0f, 8);
    text(dir / "kit.json", std::string("{\"name\":\"") + name + "\"," + extra + "\"pads\":[" + pads + "]}");
}

lv_point_t g_finger;
bool g_down = false;

struct Rig {
    guitest::GuiFixture f;
    lv_indev_t* panel = nullptr;
    float peak = 0;
    Rig() {
        panel = lv_indev_create();
        lv_indev_set_type(panel, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(panel, [](lv_indev_t*, lv_indev_data_t* d) {
            d->point = g_finger;
            d->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        });
    }
    void down(int x, int y) { g_finger = {x, y}; g_down = true; run(50); }
    void up() { g_down = false; run(50); }
    void tap(int x, int y) { down(x, y); up(); }
    void slide(int x, int y, int to) {
        down(x, y);
        for (int k = 1; k <= 5; ++k) { g_finger.x = x + (to - x) * k / 5; run(40); }
        up();
    }
    void slideDown(int x, int y, int to) {
        down(x, y);
        for (int k = 1; k <= 5; ++k) { g_finger.y = y + (to - y) * k / 5; run(40); }
        up();
    }
    void key(int i) {
        const int n = keyCount(s_ui->tab);
        int at = 0;
        while (keyAt(s_ui->tab, at) != i) ++at;
        tap((2 * at + 1) * kW / n / 2, 188);
    }
    void tab(int i) { tap(i * kW / kTabCount + 22, 224); }
    void turnTo(Ref to) {
        for (int i = 0; i < 60 && !(s_ui->focus == to); ++i) encoderTurn(1);
        CHECK(s_ui->focus == to);
        run(40);
    }
    /// @p ms of the board: audio, the pads' and the screen's time.
    void run(uint32_t ms) {
        static double due = 0;
        for (uint32_t t = 0; t < ms; t += 10) {
            f.clock.timeUs += 10000;
            f.advance(10);
            for (due += 441; due >= 64; due -= 64) {
                float out[128] = {};
                g_audio.node->mix(out, 64);
                Worker::stream();
                for (float x : out) peak = std::max(peak, std::fabs(x));
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    void idle() {
        run(300);   // what was asked is taken up
        for (int i = 0; i < 600; ++i) {
            run(50);
            if (s_ui->view.listsReady && s_ui->view.busy.empty() && !s_ui->saving) return;
        }
        CHECK(!"the worker never finished");
    }
    /// FX: the slice as the knobs stand is rendered; nothing on the screen says it is on its way.
    bool tried(int slice, const Tone& tone) {
        const auto& t = s_ui->view.trial;
        for (int i = 0; i < 600 && !(t.slice == slice && t.tone == tone); ++i) run(50);
        return t.slice == slice && t.tone == tone;
    }
    void press(uint8_t pad, uint32_t ms = 60) {
        s_padLogic->onPadPress(f.padManager, pad, 110);
        run(ms);
        s_padLogic->onPadRelease(f.padManager, pad);
    }
    void shot(const char* dir, const char* name) {
        if (dir) lvgl_headless_write_png((std::string(dir) + "/" + name + ".png").c_str());
    }
};

/// The file a slice plays: the sampler's store, which is nobody else's business.
crosspad::SampleStore* storeOf(StudioSampler& s, int track);
template <auto M> struct Open {
    friend crosspad::SampleStore* storeOf(StudioSampler& s, int track) { return (s.*M)[track]; }
};
template struct Open<&StudioSampler::store_>;
std::string sliceFile(uint8_t pad, uint8_t seq = 0) {
    const auto* slot = storeOf(s_player->sampler(), kSample)->slot(s_player->sampler().padNow(kSample, pad, seq).layers[0].slot);
    return slot ? slot->path : "";
}

/// The renders of the whole sample in a beat's folder.
std::vector<std::string> fxFiles(const std::string& folder) {
    std::vector<std::string> l;
    for (const auto& e : fsys::directory_iterator(folder))
        if (e.path().filename().string().rfind("sample_fx", 0) == 0) l.push_back(e.path().string());
    return l;
}

uint16_t events(uint8_t track) {
    Seq s;
    s_engine->readSeq(0, s);
    return s.tracks[track].count;
}
} // namespace

int main(int argc, char** argv) {
    const char* shots = argc > 1 ? argv[1] : nullptr;
    const fsys::path sd = fsys::temp_directory_path() / "beatflow_ui_sd";
    fsys::remove_all(sd);
    kit(sd / "crosspad/drums/NY_GRIT", "NY GRIT", "\"category\":\"drums\",", false);
    kit(sd / "crosspad/kits/POP_PERF", "POP PERF", "", false);
    kit(sd / "crosspad/slicer/HHB", "HHB", "\"engine\":\"slice\",", true);
    instrument(sd, "808_MPC60_Click", 36, 65.4f);
    instrument(sd, "BASS_Moog", 36, 65.4f);
    instrument(sd, "EPIANO_Rhodes_Maj7", 60, 261.6f);
    instrument(sd, "PAD_Shimmer", 60, 261.6f);
    wav(sd / "crosspad/recordings/REC_001.wav", 440, 2.4f, 7.0f, 8);
    wav(sd / "SAMPLES/Loop A.wav", 220, 1.5f, 5.0f, 4);
    text(sd / "SAMPLES/not a sound.txt", "x");
    text(sd / "SAMPLES/odd.wav", "not a wave");
    text(sd / "BEATS/BEAT_01/beat.json", "{\"format\":\"crosspad-beatflow\",\"name\":\"BEAT 01\"}");   // someone's

    Rig r;
    crosspad::setKitPathFsPrefix(sd.string());
    crosspad::PortableKitLoader kits(sd.string());
    auto& svc = crosspad::getPlatformServices();
    svc.kitManager = &kits;
    svc.setAudioModule(&g_audio);
    svc.sampleTools = &g_tools;
    svc.inputGain = &g_gain;
    g_tools.take = (sd / "crosspad/recordings/REC_001.wav").string();
    static guitest::FakeFwService fw;
    crosspad_gui::setFwViewService(&fw);

    lv_obj_t* root = lv_CreateBeatFlow(r.f.screen, nullptr);
    r.idle();
    r.run(3000);   // the toasts go
    Ui& u = *s_ui;
    CHECK(u.metro.countIn == 1);
    u.metro.countIn = 0;                           // it has a part of its own below
    setMetro();

    // What the studio's apps left on the card.
    CHECK(u.view.kits.size() == 3 && u.view.kits[0].name == "NY GRIT");
    CHECK(u.view.basses.size() == 3 && u.view.basses[0].name == "808 MPC60 Click");
    CHECK(u.view.pitches.size() == 2 && u.view.pitches[0].name == "EPIANO Rhodes Maj7");
    CHECK(!u.view.samples.empty() && u.view.samples[0].name == "KIT HHB");
    CHECK(u.meta.name == "BEAT 02");               // BEAT 01 is not written over

    // The encoder gets to everything on every tab and back round.
    for (int t = 0; t < kTabCount; ++t)
        for (int page = 0; page < (t == kTabMix ? (int)kPageCount : 1); ++page) {
            if (t != u.tab) r.tab(t);
            if (t == kTabMix) r.key(page);
            CHECK(u.tab == t);
            const auto all = objects();
            const Ref first = u.focus;
            size_t seen = 0;
            do { encoderTurn(1); ++seen; } while (!(u.focus == first) && seen < 100);
            CHECK(seen == all.size());
        }
    r.tab(kTabDrums);
    CHECK(u.focus == (Ref{Obj::Key, 0}));          // on REC

    // Every key and tab answers to a touch anywhere on it, its edges too.
    bool rec = false;
    for (int x : {47, 68, 89})
        for (int y : {172, 204}) {
            r.tap(x, y);
            rec = !rec;
            CHECK((u.st.rec == kDrums) == rec);
        }
    cmd(CmdType::Stop);
    r.run(100);
    r.tap(1, 188);                                 // CLEAR ALL at the far left: it asks, nothing is gone yet
    CHECK(u.picker == Picker::Clear);
    r.tap(200, 220);
    CHECK(u.picker == Picker::None);
    // The bar, in Studio's places: REC, PLAY, the metronome, UNDO.
    r.tap(143, 20);
    CHECK(u.st.rec == kDrums && u.st.playing && barColor() == C_REC);
    r.tap(143, 38);
    CHECK(u.st.rec < 0 && u.st.playing && barColor() == C_MINT);
    r.tap(223, 1);
    CHECK(!u.st.playing);
    const bool metronome = u.st.metronome;
    r.tap(258, 20);
    CHECK(u.st.metronome != metronome);
    r.tap(258, 20);
    CHECK(u.st.metronome == metronome);

    // The metronome's key held: its options, and it stays as it was. A bar counted before REC.
    r.down(258, 20);
    r.run(600);
    r.up();
    CHECK(u.picker == Picker::Metro);
    CHECK(u.st.metronome == metronome);
    r.tap(100, 28 + 29 + 12);
    CHECK(u.metro.countIn == 1);
    r.tap(100, 28 + 5 * 29 + 12);
    CHECK(u.metro.volume == 75);
    r.run(100);
    r.shot(shots, "19_metronome");
    onPowerBack(nullptr);
    CHECK(u.picker == Picker::None);
    r.run(3000);
    r.tap(143, 20);
    r.run(100);
    CHECK(u.st.countIn == 4);
    CHECK(barColor() == C_REC);
    r.shot(shots, "20_count_in");
    r.run(2900);
    CHECK(u.st.countIn == 0);
    CHECK(u.st.playing);
    CHECK(u.st.rec == kDrums);
    r.tap(223, 20);
    CHECK(!u.st.playing);
    u.metro.countIn = 0;
    setMetro();
    for (int t = 0; t < kTabCount; ++t)
        for (int y : {208, 238}) {
            r.tap(t * kW / kTabCount + 3, y);
            CHECK(u.tab == t);
            r.tab(t ? 0 : 1);
        }
    r.tab(kTabDrums);

    // Nothing is drawn again while nothing changes.
    r.run(3000);
    static int draws = 0;
    for (lv_obj_t* o : {s_content, s_zone[0].obj, s_zone[1].obj, s_zone[2].obj, s_zone[3].obj})
        lv_obj_add_event_cb(o, [](lv_event_t*) { ++draws; }, LV_EVENT_DRAW_MAIN, nullptr);
    draws = 0;
    r.run(2000);
    CHECK(draws == 0);

    // DRUMS: the encoder's click records, its hold plays and stops.
    encoderClick();
    r.run(30);
    for (int bar = 0; bar < 2; ++bar)
        for (int beat = 0; beat < 4; ++beat) {
            r.press(beat % 2 ? 1 : 0);
            r.run(270);
            r.press(6);
            r.run(270);
        }
    CHECK(r.peak > 0.05f);
    CHECK(events(kDrums) == 16);
    r.shot(shots, "1_drums");
    if (shots) {                                   // the parts drawn as it played make the whole picture
        r.shot(shots, "part");
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(nullptr);
        r.shot(shots, "whole");
        auto bytes = [&](const char* n) {
            std::ifstream f(std::string(shots) + "/" + n + ".png", std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(f), {});
        };
        CHECK(bytes("part") == bytes("whole"));
        fsys::remove(std::string(shots) + "/part.png");
        fsys::remove(std::string(shots) + "/whole.png");
    }
    encoderClick();
    r.run(50);
    CHECK(u.st.playing && u.st.rec < 0);
    encoderHold();
    r.run(50);
    CHECK(!u.st.playing);

    // CLEAR PAD: the snare goes, the rest stays. CLEAR ALL: a list, from the track to the beat.
    r.press(1);
    r.key(5);
    r.run(50);
    CHECK(events(kDrums) == 12);
    r.key(6);
    CHECK(u.picker == Picker::Clear && pickCount() == 4);
    r.shot(shots, "13_clear");
    r.tap(280, 220);                               // CLEAR: the track
    CHECK(u.picker == Picker::None);
    r.run(50);
    CHECK(events(kDrums) == 0);
    encoderClick();                                // ... and played again
    encoderClick();
    u.focus = {Obj::Key, 0};
    encoderClick();
    r.run(30);
    for (int k = 0; k < 16; ++k) { r.press(k % 2 ? 6 : 0); r.run(200); }
    encoderClick();
    encoderHold();
    r.run(50);
    CHECK(events(kDrums) == 16);

    // BPM: turned with the encoder, slid with a finger.
    r.turnTo({Obj::Bpm, 0});
    encoderClick();
    encoderTurn(5);
    r.run(50);
    CHECK(std::lround(u.st.bpm) == 95);
    encoderClick();
    CHECK(!u.edit);
    r.slide(24, 15, 4);
    CHECK(std::lround(u.st.bpm) < 95);

    // REC to a pad: held, it records; let go, it is there. A tap only plays.
    r.tab(kTabRec);
    CHECK(g_tools.in == crosspad::RecInput::Line);
    r.press(4, 60);
    r.run(200);
    CHECK(!fsys::exists(g_tools.take));            // the tap's own take is gone again
    CHECK(!u.view.ownPads);
    wav(sd / "crosspad/recordings/REC_001.wav", 440, 2.4f, 7.0f, 8);
    s_padLogic->onPadPress(r.f.padManager, 4, 110);
    r.run(900);
    CHECK(u.recIn == RecIn::Recording && u.recPad == 4);
    r.shot(shots, "2_rec_to_pad");
    r.tab(kTabDrums);
    CHECK(u.tab == kTabRec);                       // not away from a take
    s_padLogic->onPadRelease(r.f.padManager, 4);
    r.idle();
    CHECK(u.view.ownPads == 1u << 4 && u.view.padName[4] == "REC_001");
    CHECK(u.tab == kTabRec);                       // ready for the next pad

    // The mics: their own gain, and a take cleaned beside the one recorded.
    r.key(kRecInput);
    CHECK(g_tools.in == crosspad::RecInput::Mic);
    u.focus = {Obj::Key, kRecGain};
    encoderClick();
    CHECK(u.edit);
    setValue(u.focus, valueOf(u.focus).v - 3);
    CHECK(g_gain.db[0] == 21.0f && g_gain.db[1] == 0.0f);
    encoderClick();
    CHECK(!u.edit);
    s_padLogic->onPadPress(r.f.padManager, 4, 110);
    r.run(900);
    s_padLogic->onPadRelease(r.f.padManager, 4);
    r.idle();
    CHECK(u.view.padName[4] == "REC_001");
    CHECK(fsys::exists(sd / "crosspad/recordings/REC_001.wav"));
    CHECK(fsys::exists(sd / "crosspad/recordings/REC_001_CLEAN.wav"));
    CHECK(s_player->sampler().padNow(kDrums, 4).playable());
    r.run(3000);
    r.shot(shots, "2_rec_mic");
    fsys::remove(sd / "crosspad/recordings/REC_001_CLEAN.wav");
    r.key(kRecClean);
    CHECK(!u.micClean);
    s_padLogic->onPadPress(r.f.padManager, 4, 110);
    r.run(900);
    s_padLogic->onPadRelease(r.f.padManager, 4);
    r.idle();
    CHECK(!fsys::exists(sd / "crosspad/recordings/REC_001_CLEAN.wav"));
    r.key(kRecClean);
    CHECK(u.micClean);
    for (int i = 0; i < 3; ++i) r.key(kRecInput);
    CHECK(u.recSrc == crosspad::RecInput::Line);

    // A pad emptied, and that is kept too.
    r.tab(kTabDrums);
    r.press(8);
    r.key(6);
    movePick(2);
    encoderClick();
    r.idle();
    CHECK(u.view.ownPads == (1u << 4 | 1u << 8) && u.view.padName[8] == "-");
    CHECK(!s_player->sampler().padNow(kDrums, 8).playable());
    r.tab(kTabRec);

    // REC to SLICER: longer than what memory holds, so it is played off the card.
    wav(sd / "crosspad/recordings/REC_002.wav", 440, 24.0f, 7.0f, 80);
    const std::string shortTake = g_tools.take;
    g_tools.take = (sd / "crosspad/recordings/REC_002.wav").string();
    r.key(0);
    r.run(500);
    r.key(0);
    r.idle();
    CHECK(u.tab == kTabSample && u.view.sampleFrames == 24u * 44100);
    const crosspad::KitPad cut = s_player->sampler().padNow(kSample, 3);
    CHECK(cut.layerCount == 1 && cut.choke == 1 && cut.layers[0].start == u.view.slices.start[3]);
    s_engine->pushHit(Hit{kSample, StudioSampler::kWhole, 110});
    r.run(1500);
    r.peak = 0;
    r.run(2000);
    CHECK(r.peak > 0.02f);                         // long past its head
    CHECK(s_player->sampler().wholeAt() > 3 * 44100);
    CHECK(s_player->sampler().starved() == 0);
    r.key(2);
    r.key(2);                                      // CHOP AUTO: from its level, not its frames
    r.idle();
    CHECK(u.view.chopMode == ChopMode::Auto && u.view.slices.count == 16);
    s_worker->moveCut(2, 3000);
    r.run(300);
    CHECK(s_player->sampler().padNow(kSample, 2).layers[0].start == u.view.slices.start[2]);
    g_tools.take = shortTake;
    s_worker->rechop(ChopMode::Equal16);
    r.run(300);
    r.tab(kTabRec);
    r.key(0);
    r.run(1500);
    r.key(0);
    r.idle();
    CHECK(u.tab == kTabSample);
    CHECK(u.view.hasSample && u.view.slices.count == 16);
    r.run(3000);
    r.shot(shots, "3_slicer");
    for (int round = 0; round < 2; ++round)        // every slice is heard, and again
        for (uint8_t p = 0; p < 16; ++p) {
            r.run(400);
            r.peak = 0;
            r.press(p);
            if (r.peak < 0.02f) std::printf("slice %d: %.4f\n", p + 1, (double)r.peak);
            CHECK(r.peak > 0.02f);
        }

    // Cut by hand: the sample plays, the pads cut it where it is.
    r.key(3);
    CHECK(u.handCut);
    r.run(500);
    r.press(9, 40);
    r.run(500);
    r.press(3, 40);
    r.run(300);
    r.shot(shots, "4_chop_by_hand");
    r.key(3);
    r.idle();
    CHECK(!u.handCut && u.view.slices.count == 3 && u.view.chopMode == ChopMode::Hand);
    CHECK(std::abs((int)u.view.slices.start[1] - 24000) < 6000);
    CHECK(std::abs((int)(u.view.slices.start[2] - u.view.slices.start[1]) - 24500) < 6000);
    r.key(0);
    r.press(1);
    r.run(400);
    r.press(2);
    r.run(3000);
    CHECK(events(kSample) == 2);
    r.key(0);

    // 808 and PITCH in one key.
    r.tab(kTabBass);
    encoderClick();
    r.press(0, 500);
    r.run(200);
    r.press(4, 400);
    r.run(3000);
    CHECK(events(kBass) == 2);
    r.shot(shots, "5_808");
    r.tab(kTabPitch);
    encoderClick();
    for (uint8_t p : {0, 2, 4}) s_padLogic->onPadPress(r.f.padManager, p, 100);   // a chord
    r.run(700);
    for (uint8_t p : {0, 2, 4}) s_padLogic->onPadRelease(r.f.padManager, p);
    r.run(3000);
    CHECK(events(kPitch) == 3);
    encoderClick();
    r.tap(183, 20);                                // UNDO on the bar: the chord, not the drums
    r.run(100);
    CHECK(events(kPitch) == 0 && events(kDrums) == 16);

    // SEQ.
    r.tab(kTabSeq);
    r.shot(shots, "6_seq");

    // DOUBLE: one bar with its notes to two, four, eight, no further; UNDO back to one.
    {
        const int was = u.st.bars, n = events(kDrums), slices = events(kSample), bass = events(kBass);
        const int from = was;
        for (int bars = from * 2; bars <= kMaxBars; bars *= 2) {
            r.key(kSeqDouble);
            r.run(100);
            CHECK(u.st.bars == bars);
            CHECK(events(kDrums) == n * bars / from && events(kSample) == slices * bars / from && events(kBass) == bass * bars / from);
        }
        r.shot(shots, "6_seq_8_bars");
        r.key(kSeqDouble);
        r.run(100);
        CHECK(u.st.bars == kMaxBars && events(kDrums) == n * kMaxBars / from);
        const bool playing = u.st.playing;
        if (!playing) cmd(CmdType::Play);
        r.run(1500);
        for (int t : {kTabDrums, kTabBass, kTabPitch}) {
            r.tab(t);
            r.run(300);
            r.shot(shots, t == kTabDrums ? "6_drums_8_bars" : t == kTabBass ? "6_808_8_bars" : "6_pitch_8_bars");
        }
        r.tab(kTabSeq);
        for (int bars = kMaxBars; bars > from; bars /= 2) r.tap(183, 20);
        if (!playing) cmd(CmdType::Stop);
        r.run(100);
        CHECK(u.st.bars == was && events(kDrums) == n && events(kSample) == slices && events(kBass) == bass);
    }

    // The tiles lie as the pads do: A over nothing, bottom left, E above it.
    CHECK(seqOfCell(4) == 0 && seqOfCell(0) == 4);
    {
        const bool playing = u.st.playing;
        if (playing) cmd(CmdType::Stop);
        r.run(100);
        newSeq();                                  // B
        r.run(100);
        CHECK(u.st.current == 1);
        r.tap(40, kContentY + 39 + 15);
        r.run(50);
        CHECK(u.st.current == 0);

        // STEPS: the encoder walks, its click sets and takes out, the pad is the row.
        r.tab(kTabDrums);
        r.press(3);
        const int n = events(kDrums);
        r.key(kKeySteps);
        CHECK(u.steps && u.cursor == 0 && u.drumSel == 3);
        encoderTurn(5);
        encoderClick();
        r.run(100);
        CHECK(events(kDrums) == n + 1 && stepEvent() && stepEvent()->tick == 5 * kStepTicks && stepEvent()->vel == 100);
        r.slide(160, 54, 130);                     // its velocity, by a finger; then the encoder has it
        CHECK(stepEvent()->vel < 100 && u.edit);
        const int vel = stepEvent()->vel;
        encoderTurn(1);
        r.run(50);
        CHECK(stepEvent()->vel == vel + 3 && events(kDrums) == n + 1);
        encoderClick();
        r.run(3000);
        r.shot(shots, "14_steps_drums");
        encoderTurn(12);                           // the next bar
        CHECK(u.cursor == 17 && stepsFirst() == 16);
        encoderTurn(-12);
        encoderClick();
        r.run(100);
        CHECK(events(kDrums) == n && !stepEvent());
        r.tap(183, 20);                            // UNDO: it is back; and out again
        r.run(100);
        CHECK(events(kDrums) == n + 1);
        encoderClick();
        r.run(100);
        CHECK(events(kDrums) == n);
        encoderTurn(-6);                           // before the first: the pad below, its last step
        CHECK(u.drumSel == 2 && u.cursor == steps() - 1);
        r.tap(64 + 3 * 16 + 5, kContentY + 5);     // a touch moves there, one more sets it
        CHECK(events(kDrums) == n && u.cursor % 16 == 3);
        onPowerBack(nullptr);
        CHECK(!u.steps);

        r.tab(kTabBass);
        r.press(2, 100);
        r.key(kKeySteps);
        const int b = events(kBass);
        encoderTurn(9 - u.cursor);
        r.slide(290, 54, 300);                     // LEN, before the note is there
        u.edit = false;
        u.stepLen = 3;
        encoderClick();
        r.run(100);
        CHECK(events(kBass) == b + 1 && stepEvent() && stepEvent()->len == 3 * kStepTicks);
        r.run(3000);
        r.shot(shots, "15_steps_808");
        encoderClick();
        r.run(100);
        CHECK(events(kBass) == b);
        r.tab(kTabSample);
        CHECK(!u.steps);
        r.key(kKeySteps);
        r.run(3000);
        r.shot(shots, "16_steps_slicer");
        r.key(kKeySteps);

        // Note repeat: a touch turns it on and off, a slide and the encoder choose it.
        r.tab(kTabDrums);
        r.down(270, 54);
        CHECK(u.repeat == 4 && u.edit);            // at once, not when the finger leaves
        r.up();
        CHECK(u.repeat == 4);
        bool heard = false;
        s_padLogic->onPadPress(r.f.padManager, 6, 110);
        for (int k = 0; k < 40; ++k) { r.run(20); heard |= s_player->sampler().active() > 0; }
        r.shot(shots, "17_repeat");
        s_padLogic->onPadRelease(r.f.padManager, 6);
        CHECK(heard);
        CHECK(events(kDrums) == n);                // nothing records
        r.tap(270, 54);
        CHECK(u.repeat == 0 && u.repeatLast == 4 && !u.edit);
        r.shot(shots, "17_repeat_off");
        r.slide(270, 54, 300);                     // from off: slid, it is on at another rate
        CHECK(u.repeat == 5 && u.edit);
        r.tap(270, 54);
        CHECK(u.repeat == 0);
        // The encoder: a click on, a turn the rate, a click done, a click off.
        r.turnTo({Obj::Repeat, 0});
        encoderClick();
        CHECK(u.repeat == 5 && u.edit);
        encoderTurn(-1);
        CHECK(u.repeat == 4);
        encoderTurn(-20);
        CHECK(u.repeat == 1);                      // never off by turning
        encoderTurn(3);
        encoderClick();
        CHECK(u.repeat == 4 && !u.edit);
        encoderClick();
        CHECK(u.repeat == 0 && !u.edit);
        // Held with a finger while a pad plays: for that long only.
        r.down(270, 54);
        r.press(6, 300);
        CHECK(u.repeat == 4);
        r.up();
        CHECK(u.repeat == 0 && !u.edit);
        // Only where REP is seen.
        r.tap(270, 54);
        r.tab(kTabMix);
        CHECK(!s_padsRepeat.load());
        r.tab(kTabBass);
        CHECK(s_padsRepeat.load());
        r.key(kKeySteps);
        CHECK(!s_padsRepeat.load() && u.repeat == 4);
        r.key(kKeySteps);
        r.tap(270, 54);
        CHECK(u.repeat == 0);

        // EQ, a page of MIX.
        r.tab(kTabMix);
        r.key(kPageEq);
        r.turnTo({Obj::Item, 5});                  // SLICER, LOW
        encoderClick();
        encoderTurn(4);
        encoderClick();
        CHECK(snd().eq[kSample][kEqLow] == 4 && u.trackSel == kSample);
        r.tap(200, kContentY + 20);                // 808, HIGH, taken hold of
        encoderClick();
        encoderTurn(-3);
        encoderClick();
        CHECK(snd().eq[kBass][kEqHigh] == -3);
        r.run(100);
        r.shot(shots, "18_eq");
        r.tap(270, 54);                            // FLAT: the chosen track's
        CHECK(snd().eq[kBass][kEqHigh] == 0 && snd().eq[kSample][kEqLow] == 4);
        r.key(kPageTracks);
        if (playing) cmd(CmdType::Play);
        r.run(100);
    }

    // MIX: tracks, by finger and by encoder.
    r.tab(kTabMix);
    r.key(kPageTracks);
    r.idle();
    const uint32_t before = u.view.saveRev;
    r.slideDown(40, 90, 120);
    CHECK(u.meta.level[kDrums] < 70);
    r.tap(20, 155);
    r.run(50);
    CHECK(u.st.mute[kDrums]);
    r.tap(20, 155);
    r.shot(shots, "7_mix_tracks");
    // The pads' own mixer.
    r.key(kPagePads);
    r.press(6);
    CHECK(u.drumSel == 6 && u.focus == (Ref{Obj::Item, (uint8_t)cellOfPad(6)}));
    encoderClick();
    encoderTurn(-6);
    encoderClick();
    CHECK(snd().pads[6].level == 70);
    r.tap(260, 54);                                // LEVEL → PAN
    r.turnTo({Obj::Item, (uint8_t)cellOfPad(6)});
    encoderClick();
    encoderTurn(4);
    encoderClick();
    CHECK(snd().pads[6].pan == 20 && snd().pads[6].level == 70);
    r.tap(260, 54);
    r.tap(260, 54);
    r.run(3000);
    r.shot(shots, "8_mix_pads");
    // MASTER.
    r.key(kPageMaster);
    r.turnTo({Obj::Item, kPress});
    encoderClick();
    encoderTurn(20);
    encoderClick();
    CHECK(u.meta.master.knob[kPress] == 75);
    r.shot(shots, "9_mix_master");
    r.tap(260, 54);
    CHECK(!u.meta.master.on);
    r.tap(260, 54);
    // Effects: as long as a pad or a finger is down, the encoder latches.
    r.key(kPageFx);
    s_padLogic->onPadPress(r.f.padManager, kFxStutter8, 100);
    r.down(40, 78);
    CHECK(s_player->master().fx() == (1u << kFxStutter8 | 1u << kFxEcho));
    r.shot(shots, "10_mix_effects");
    r.up();
    s_padLogic->onPadRelease(r.f.padManager, kFxStutter8);
    CHECK(s_player->master().fx() == 0);
    u.focus = {Obj::Item, 0};
    encoderClick();
    CHECK(s_player->master().fx() == 1u << kFxEcho);
    onPowerBack(nullptr);
    CHECK(s_player->master().fx() == 0);

    // Nothing on the card while it plays; saved by itself once stopped.
    CHECK(u.st.playing);
    CHECK(u.view.saveRev == before);
    encoderHold();
    r.run(2500);
    r.idle();
    CHECK(fsys::exists(sd / "BEATS/BEAT_02/beat.json"));
    CHECK(fsys::exists(sd / "BEATS/BEAT_02/sample.wav"));
    CHECK(fsys::exists(sd / "BEATS/BEAT_02/pad_05.wav"));
    CHECK(!beatUnsaved());
    r.run(200);
    const uint32_t saves = u.view.saveRev;
    cmd(CmdType::Play);
    r.run(6000);
    cmd(CmdType::Stop);
    r.run(3000);
    CHECK(u.view.saveRev == saves);                // played, not changed: no save

    // A new beat right after a change: the change is on the card first.
    u.meta.level[kBass] = 42;
    r.tap(103, 20);
    CHECK(u.picker == Picker::Menu);
    r.shot(shots, "11_menu");
    r.tap(100, kListY + kRowH + 10);               // New beat
    CHECK(u.confirm == Confirm::NewBeat);
    r.tap(240, 220);                               // YES
    r.idle();
    r.run(1000);
    r.idle();
    CHECK(events(kDrums) == 0);
    CHECK(u.meta.name == "BEAT 03");
    r.run(3000);
    CHECK(!fsys::exists(sd / "BEATS/BEAT_03"));    // empty: not kept

    // The first beat again, with all it had -- even with its last save cut short.
    s_worker->loadKit(1);
    r.idle();
    CHECK(!u.view.ownPads);
    fsys::rename(sd / "BEATS/BEAT_02/beat.json", sd / "BEATS/BEAT_02/beat.json.bak");
    u.openNext = (sd / "BEATS/BEAT_02").string();
    saveThen(After::Open);
    r.idle();
    r.run(1000);
    r.idle();
    CHECK(u.meta.name == "BEAT 02" && u.meta.level[kBass] == 42);
    CHECK(snd().eq[kSample][kEqLow] == 4);
    CHECK(events(kDrums) == 16 && events(kSample) == 2 && events(kBass) == 2);
    CHECK(u.view.hasSample && u.view.sampleName == "REC_001" && u.view.slices.count == 3);
    CHECK(u.view.ownPads == (1u << 4 | 1u << 8) && u.view.padName[4] == "REC_001");
    CHECK(!s_player->sampler().padNow(kDrums, 8).playable());
    CHECK(snd().pads[6].pan == 20 && u.meta.master.knob[kPress] == 75);
    CHECK(!beatUnsaved());

    // A Slicer kit with its own cuts, from the list; a file heard before it is taken.
    r.tab(kTabSample);
    r.tap(100, 54);
    CHECK(u.picker == Picker::Sample);
    CHECK(pickCount() == 1 + (int)u.view.samples.size());
    encoderTurn(2);
    r.run(500);
    CHECK(g_tools.previews == 1);
    r.shot(shots, "12_list");
    encoderTurn(-1);
    encoderClick();
    r.idle();
    CHECK(u.view.sampleName == "HHB" && u.view.slices.count == 16 && u.view.slices.start[1] == 5000);

    // The card's folders, from DRUMS: down to a kit's sounds, each heard, one after another on the pads.
    r.tab(kTabDrums);
    r.press(11);
    r.key(kKeySample);
    r.idle();
    CHECK(u.picker == Picker::Browse);
    CHECK(pickText(0).find("SAMPLES") != std::string::npos);
    r.shot(shots, "21_browse_start");
    auto row = [&](const char* name) {
        for (int i = 0; i < pickCount(); ++i)
            if (pickText(i).find(name) != std::string::npos) return i;
        return -1;
    };
    auto take = [&](const char* name) {
        const int to = row(name);
        CHECK(to >= 0);
        if (to < 0) return;
        encoderTurn(to - u.pickSel);
        r.run(40);
        encoderClick();
        r.idle();
    };
    take("Drum kits");
    CHECK(row("NY GRIT") == 1);
    take("NY GRIT");                               // and through its SAMPLES
    CHECK(pickCount() == 17);
    CHECK(pickText(1) == "1");
    CHECK(pickText(3) == "3");                     // not 1, 10, 11
    CHECK(pickText(16) == "16");
    const int heard = g_tools.previews;
    encoderTurn(1);
    r.run(500);
    CHECK(g_tools.previews == heard + 1);
    encoderClick();
    r.idle();
    CHECK(u.picker == Picker::Browse);
    CHECK(u.view.ownPads == (1u << 4 | 1u << 8 | 1u << 11));
    CHECK(u.view.padName[11] == "2");
    r.press(12);
    encoderTurn(1);
    encoderClick();
    r.idle();
    CHECK(u.view.padName[12] == "3");
    r.shot(shots, "22_browse_kit");
    onPowerBack(nullptr);                          // a folder up, on the one it came from
    r.idle();
    CHECK(pickText(u.pickSel).find("NY GRIT") != std::string::npos);
    take("BACK");
    CHECK(browseFirst() == 0);
    take("SAMPLES");
    CHECK(row("not a sound") < 0);
    take("odd");
    r.run(100);
    CHECK(u.toast.find("pad 13") == 0);            // said over the list
    r.shot(shots, "23_browse_refused");
    r.tap(200, 220);
    CHECK(u.picker == Picker::None);
    CHECK(u.view.padName[12] == "3");
    // The same from MIX / PADS, where it was left; and for SLICER.
    r.tab(kTabMix);
    r.key(kPagePads);
    r.tap(100, 54);
    r.idle();
    CHECK(u.picker == Picker::Browse);
    CHECK(row("odd") >= 0);
    r.tap(200, 220);
    r.tab(kTabSample);
    r.tap(100, 54);
    encoderClick();
    r.idle();
    CHECK(u.browseFor == kSample);
    take("Loop A");
    CHECK(u.picker == Picker::None);
    CHECK(u.view.sampleName == "Loop A");

    // EDIT: a pad's sound cut, turned round, filtered; kept with the beat, the kit's file as it was.
    r.tab(kTabDrums);
    r.press(2);
    const auto kitPad = s_player->sampler().padNow(kDrums, 2);
    r.key(kKeyEdit);
    r.run(100);
    r.idle();
    CHECK(editing() && editCuts() && itemCount() == 6);
    CHECK(u.focus == (Ref{Obj::Key, kEdStart}));
    const int len = editLenMs();
    CHECK(len >= 290);
    encoderClick();
    encoderTurn(50);
    encoderClick();
    CHECK(u.edit && u.fine);
    encoderTurn(3);
    encoderClick();
    CHECK(!u.edit && !u.fine);
    r.run(300);
    r.idle();
    CHECK(trimValue(kEdStart).v >= 50 && trimValue(kEdStart).v <= 54);
    CHECK(s_player->sampler().padNow(kDrums, 2).layers[0].start > 2000);
    CHECK(s_player->sampler().padNow(kDrums, 2).gain == kitPad.gain);
    r.shot(shots, "25_edit");
    r.key(kEdReverse);
    setValue({Obj::Item, kEvHp}, 10);
    setValue({Obj::Item, kEvChoke}, 3);
    r.key(kEdNorm);
    r.run(300);
    r.idle();
    CHECK(s_player->sampler().padNow(kDrums, 2).playable());
    CHECK(s_player->sampler().padNow(kDrums, 2).choke == 3);
    CHECK(s_player->sampler().padNow(kDrums, 2).gain != kitPad.gain);
    CHECK(s_player->sampler().padNow(kDrums, 2).layers[0].start == 0);      // a copy of the part that plays
    auto copies = [&] {
        int n = 0;
        if (fsys::exists(sd / "BEATS/.edit")) for (auto& f : fsys::directory_iterator(sd / "BEATS/.edit")) n += f.is_regular_file();
        return n;
    };
    CHECK(copies() >= 1);
    r.run(3000);
    r.shot(shots, "26_edit_fx");
    r.tap(300, 68 + 60);                           // the picture touched and let go: END is chosen, the pad heard
    CHECK(u.focus == (Ref{Obj::Key, kEdEnd}) && !u.edit);
    // Saved, another beat, opened again.
    const PadEdit was = snd().edit[2];
    const std::string name = u.meta.name;
    saveBeat(false);
    r.idle();
    const std::string folder = u.view.folder;
    s_worker->loadKit(u.view.kit);
    r.idle();
    CHECK(!snd().edit[2].any());
    CHECK(s_player->sampler().padNow(kDrums, 2).choke == kitPad.choke);
    s_worker->openBeat(folder);
    r.idle();
    r.run(100);
    CHECK(u.meta.name == name);
    CHECK(snd().edit[2].start == was.start && snd().edit[2].hp == was.hp && snd().edit[2].reverse && snd().edit[2].norm);
    CHECK(s_player->sampler().padNow(kDrums, 2).choke == 3);
    CHECK(editNow().choke == 3);
    // Turned while another kit was on its way: it was of the sound before.
    s_worker->loadKit(u.view.kit);
    s_worker->editPad(0, 2, u.padRevSeen[2], was);
    r.idle();
    r.run(100);
    CHECK(!snd().edit[2].any());
    CHECK(s_player->sampler().padNow(kDrums, 2).choke == kitPad.choke);
    // DEL asks once more; the power button leaves.
    r.press(3);
    r.run(100);
    r.idle();
    CHECK(editing() && u.drumSel == 3 && editCuts() && !snd().edit[3].any());
    r.key(kEdDelete);
    r.idle();
    CHECK(s_player->sampler().padNow(kDrums, 3).playable());
    r.key(kEdDelete);
    r.idle();
    r.run(100);
    r.idle();
    CHECK(!s_player->sampler().padNow(kDrums, 3).playable());
    CHECK(editReady() && !editCuts());
    r.run(3000);
    r.shot(shots, "27_edit_empty");
    onPowerBack(nullptr);
    CHECK(!editing() && u.focus == (Ref{Obj::Key, kKeyEdit}));

    // The same EDIT on SLICER's slices, which carry their level, pan and pitch along.
    r.tab(kTabSample);
    if (!sliceCount()) { s_worker->loadSample((sd / "SAMPLES/Loop A.wav").string()); r.idle(); }
    CHECK(sliceCount() == 16);
    r.run(3000);
    r.shot(shots, "28_slicer_keys");
    r.press(2);
    const crosspad::KitPad asCut = s_player->sampler().padNow(kSample, 2);
    r.key(kKeyEdit);
    r.run(100);
    r.idle();
    CHECK(editing() && !toning() && editCuts() && itemCount() == 6);
    CHECK(u.view.padSound.track == kSample && u.view.padSound.frames == u.view.slices.endOf(2) - u.view.slices.start[2]);
    setValue({Obj::Key, kEdStart}, 20);
    setValue({Obj::Item, kEvVol}, 50);
    setValue({Obj::Item, kEvPitch}, 5);
    r.run(300);
    r.idle();
    CHECK(s_player->sampler().padNow(kSample, 2).layers[0].start == asCut.layers[0].start + 882);
    CHECK(s_player->sampler().padNow(kSample, 2).gain < asCut.gain);
    CHECK(s_player->sampler().padNow(kSample, 1).gain == asCut.gain);
    r.key(kEdReverse);
    r.run(300);
    r.idle();
    CHECK(s_player->sampler().padNow(kSample, 2).playable() && s_player->sampler().padNow(kSample, 2).layers[0].start == 0);
    r.run(3000);
    r.shot(shots, "29_slice_edit");
    r.press(5);
    r.run(100);
    r.idle();
    CHECK(editing() && u.sliceSel == 5 && editCuts() && !snd().slice[5].any());
    setValue({Obj::Item, kEvChoke}, 4);
    r.run(300);
    r.idle();
    CHECK(s_player->sampler().padNow(kSample, 5).choke == 4);
    r.key(kEdDelete);                              // RESET: at once, the slice is there
    r.run(300);
    r.idle();
    CHECK(!snd().slice[5].any() && s_player->sampler().padNow(kSample, 5).choke == asCut.choke && snd().slice[2].any());
    onPowerBack(nullptr);
    CHECK(!editing() && u.focus == (Ref{Obj::Key, kKeyEdit}));

    // FX: a knob at rest is heard on the slice, a pad takes another, CANCEL leaves the sample as it was.
    const std::string raw = sliceFile(1);
    r.press(1);
    r.key(kKeyTone);
    CHECK(!u.toneAll);
    r.key(kTnScope);
    CHECK(u.toneAll);
    CHECK(toning() && !editing() && itemCount() == kToneKnobs && u.focus.o == Obj::Key);
    u.focus = {Obj::Item, 0};
    CHECK(s_padsDo.load() == kPadsScreen);
    r.run(3000);
    r.peak = 0;
    encoderClick();
    encoderTurn(12);
    encoderClick();
    CHECK(u.tone.v[kToneDrive] == 60 && tonePreset() < 0);
    r.run(600);
    r.idle();
    r.run(200);
    CHECK(r.tried(1, u.tone));
    r.run(200);
    CHECK(r.peak > 0.02f);
    CHECK(raw != sliceFile(1));
    CHECK(raw == sliceFile(0));
    r.shot(shots, "30_fx");
    r.press(4);
    r.idle();
    CHECK(r.tried(4, u.tone.rendered()));
    CHECK(raw == sliceFile(1));
    r.key(kTnWas);
    r.idle();
    CHECK(u.toneWas && r.tried(4, Tone{}));
    r.key(kTnPreset);
    CHECK(!u.toneWas && tonePreset() == 1);
    r.run(500);
    r.idle();
    r.run(3000);
    r.shot(shots, "31_fx_preset");
    r.key(kTnCancel);
    r.idle();
    CHECK(!toning() && !lookOn().tone.any() && s_padsDo.load() == kSample);
    CHECK(raw == sliceFile(4));
    // APPLY: all of them, the cuts and the slices' edits where they were.
    const Slices cuts = u.view.slices;
    r.key(kKeyTone);
    for (int k = 0; k < 5; ++k) r.key(kTnPreset);
    CHECK(tonePreset() == 5 && u.tone.v[kTonePitch] == -5);
    r.key(kTnApply);
    r.idle();
    r.run(100);
    CHECK(!toning() && lookOn().tone == kTonePreset[5].tone);
    CHECK(raw != sliceFile(0));
    CHECK(!std::memcmp(cuts.start, u.view.slices.start, sizeof cuts.start) && snd().slice[2].any() && u.view.slices.count == 16);
    r.run(3000);
    r.shot(shots, "32_fx_on");
    r.peak = 0;
    r.press(3, 200);
    CHECK(r.peak > 0.02f);
    // Kept with the beat, the sample as it came beside it.
    {
        saveBeat(false);
        r.idle();
        const std::string with = u.view.folder;
        CHECK(fsys::exists(with + "/sample.wav") && fxFiles(with).size() == 1);
        s_worker->clearSample();
        r.idle();
        r.run(100);
        CHECK(!sliceCount() && !snd().slice[2].any() && !lookOn().tone.any());
        s_worker->openBeat(with);
        r.idle();
        r.run(300);
        CHECK(lookOn().tone == kTonePreset[5].tone && snd().slice[2].edit.reverse && snd().slice[2].mix.semis == 5 && sliceCount() == 16);
        CHECK(fxFiles(with).size() == 1 && sliceFile(0) == fxFiles(with)[0]);
        // One of before 0.9.9 has it under one name.
        fsys::rename(fxFiles(with)[0], with + "/sample_fx.wav");
        s_worker->openBeat(with);
        r.idle();
        r.run(300);
        CHECK(sliceFile(0) == with + "/sample_fx.wav");
        CHECK(!beatUnsaved());
        CHECK(!u.view.opened && u.loading.empty());    // a beat read by the engine is held by nobody
        // Its file gone, it is made again.
        fsys::remove(with + "/sample_fx.wav");
        s_worker->openBeat(with);
        r.idle();
        r.run(300);
        CHECK(lookOn().tone == kTonePreset[5].tone && s_player->sampler().padNow(kSample, 0).playable());
        // Memory as good as full: FX still go through; and off again, saved, the file goes.
        hostPsramFree = 440 * 1024;
        r.key(kKeyTone);
        r.key(kTnReset);
        r.run(500);
        r.idle();
        r.key(kTnPreset);
        r.key(kTnApply);
        r.idle();
        CHECK(lookOn().tone == kTonePreset[1].tone);
        hostPsramFree = 8u * 1024 * 1024;
        r.key(kKeyTone);
        r.key(kTnReset);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(!lookOn().tone.any());
        saveBeat(false);
        r.idle();
        CHECK(fxFiles(with).empty() && fsys::exists(with + "/sample.wav"));
        for (uint8_t p = 0; p < 16; ++p) CHECK(s_player->sampler().padNow(kSample, p).playable());
    }
    // SPACE is live: a slice rings on after its end, nothing is rendered, and the beat keeps it.
    {
        r.key(kKeyTone);
        Tone hall;
        hall.v[kToneSpace] = 85;
        setTone(hall);
        r.run(300);
        CHECK(r.tried(u.sliceSel, Tone{}));
        r.run(4500);
        r.shot(shots, "35_fx_space");
        s_engine->pushHit(Hit{kSample, (uint8_t)u.sliceSel, 110});
        r.run(700);
        r.peak = 0;
        r.run(200);
        CHECK(r.peak > 0.005f);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(lookOn().tone == hall);
        CHECK(sliceFile(0).find(".edit") == std::string::npos);
        saveBeat(false);
        r.idle();
        const std::string with = u.view.folder;
        CHECK(fxFiles(with).empty());
        s_worker->openBeat(with);
        r.idle();
        r.run(300);
        CHECK(lookOn().tone == hall);
        r.key(kKeyTone);
        for (int k = 0; k < 8; ++k) r.key(kTnPreset);       // WIDE
        CHECK(tonePreset() == 7 || tonePreset() == 8);
        r.run(300);
        CHECK(r.tried(u.sliceSel, u.tone.rendered()));
        r.key(kTnReset);
        r.key(kTnApply);
        r.idle();
        r.run(4500);
        CHECK(!lookOn().tone.any());
    }
    // Another sample while a page of the one before is open: it closes.
    r.key(kKeyTone);
    CHECK(toning());
    s_worker->loadSample((sd / "crosspad/recordings/REC_001.wav").string());
    r.idle();
    r.run(100);
    CHECK(!toning() && !lookOn().tone.any() && !snd().slice[2].any());
    // A slice of 20 s is tried by its first seconds; what is moot is dropped, and what was asked last is what is heard.
    {
        s_worker->loadSample((sd / "crosspad/recordings/REC_002.wav").string());
        r.idle();
        Slices two;
        two.count = 2;
        two.start[1] = 4 * 44100;
        two.end = 24 * 44100;
        s_worker->setCuts(two);
        r.idle();
        r.run(100);
        CHECK(sliceCount() == 2);
        const std::string whole = sliceFile(1);
        r.key(kKeyTone);
        r.press(1);
        r.idle();
        WavFile tried;
        CHECK(r.tried(1, Tone{}));
        CHECK(openWav(sliceFile(1), tried) && tried.frames == 2 * 44100);
        CHECK(s_player->sampler().padNow(kSample, 1).playable());
        r.key(kTnPreset);
        hearTone();
        r.key(kTnPreset);
        hearTone();
        r.idle();
        r.run(100);
        CHECK(r.tried(1, kTonePreset[2].tone));
        CHECK(u.view.message.find("FX: ") != 0);          // a render dropped is no failure
        hearTone();
        setTone(kTonePreset[5].tone);
        hearTone();
        r.key(kTnCancel);
        r.idle();
        r.run(100);
        CHECK(u.view.trial.slice < 0 && sliceFile(1) == whole && !lookOn().tone.any());
        r.key(kKeyTone);
        setTone(kTonePreset[1].tone);
        hearTone();
        r.key(kTnApply);                           // over a trial on its way
        r.idle();
        r.run(100);
        CHECK(lookOn().tone == kTonePreset[1].tone && u.view.trial.slice < 0);
        CHECK(openWav(sliceFile(1), tried) && tried.frames == 24u * 44100);
    }
    // FX of one slice: the others play on as they were, each may have its own, and the beat keeps them.
    {
        s_worker->loadSample((sd / "SAMPLES/Loop A.wav").string());
        r.idle();
        r.run(100);
        CHECK(sliceCount() == 16);
        const std::string whole = sliceFile(0);
        Tone sweep, crush, hall;
        sweep.v[kTonePhaser] = 70;
        crush.v[kToneCrush] = 60;
        hall.v[kToneSpace] = 85;
        r.press(2);
        r.key(kKeyTone);
        u.toneAll = false;
        setTone(sweep);
        r.press(6);                                 // the third's are put aside, the seventh starts clean
        CHECK(u.toneNew.has(2) && !u.tone.any());
        setTone(crush);
        r.press(2);
        CHECK(u.tone == sweep && u.toneNew.has(6));
        r.run(3000);
        r.shot(shots, "36_fx_slices");
        r.key(kTnCancel);
        r.idle();
        CHECK(!lookOn().sliceTones.own && sliceFile(2) == whole && sliceFile(6) == whole);
        r.key(kKeyTone);
        CHECK(!u.tone.any() && !u.toneNew.own);
        setTone(sweep);
        r.press(6);
        setTone(crush);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(!toning() && !lookOn().tone.any() && u.view.trial.slice < 0);
        CHECK(lookOn().sliceTones.own == (1u << 2 | 1u << 6));
        CHECK(toneOf(2) == sweep);
        CHECK(toneOf(6) == crush);
        CHECK(sliceFile(2) != whole);
        CHECK(sliceFile(6) != whole);
        CHECK(sliceFile(2) != sliceFile(6));
        for (uint8_t p : {0, 1, 3, 5, 7, 15}) CHECK(sliceFile(p) == whole);
        WavFile own;
        CHECK(openWav(sliceFile(2), own) && own.frames == u.view.slices.endOf(2) - u.view.slices.start[2]);
        CHECK(beatUnsaved());
        r.run(3000);
        r.shot(shots, "37_fx_slices_on");
        // EDIT goes on top of it, and its RESET leaves the FX.
        r.press(2);
        const std::string fx = sliceFile(2);
        r.key(kKeyEdit);
        r.run(100);
        r.idle();
        CHECK(editCuts() && u.view.padSound.frames == own.frames);
        setValue({Obj::Item, kEvVol}, 50);
        r.run(300);
        r.idle();
        CHECK(sliceFile(2) == fx);
        r.key(kEdDelete);
        r.run(300);
        r.idle();
        CHECK(sliceFile(2) == fx);
        onPowerBack(nullptr);
        // Saved, opened again: made again from the original.
        saveBeat(false);
        r.idle();
        r.run(100);
        CHECK(!beatUnsaved());
        const std::string with = u.view.folder;
        CHECK(fxFiles(with).empty());
        s_worker->openBeat(with);
        r.idle();
        r.run(300);
        CHECK(toneOf(2) == sweep);
        CHECK(toneOf(6) == crush);
        CHECK(sliceFile(2).find(".edit") != std::string::npos);
        CHECK(sliceFile(3) == with + "/sample.wav");
        CHECK(!beatUnsaved());
        // SPACE on one: nothing is rendered, it rings over the next, which sends nothing itself.
        r.press(4);
        r.key(kKeyTone);
        setTone(hall);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(toneOf(4) == hall);
        CHECK(sliceFile(4) == with + "/sample.wav");
        auto tail = [&](uint8_t pad) {
            r.run(6000);
            s_engine->pushHit(Hit{kSample, pad, 110});
            r.run(900);
            r.peak = 0;
            r.run(200);
            return r.peak;
        };
        const float rings = tail(4), next = tail(5), other = tail(0);
        std::printf("after a slice with SPACE %.4f, without %.4f, %.4f\n", rings, next, other);
        CHECK(rings > 0.005f);
        CHECK(next < 0.0005f);
        // One of them as recorded, while all have FX; then all alike, and theirs are over.
        r.press(2);
        r.key(kKeyTone);
        CHECK(u.tone == sweep);
        r.key(kTnReset);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(!lookOn().sliceTones.has(2));
        CHECK(sliceFile(2) == with + "/sample.wav");
        CHECK(lookOn().sliceTones.has(6));
        r.key(kKeyTone);
        r.key(kTnScope);
        CHECK(u.toneAll);
        setTone(crush);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(lookOn().tone == crush);
        CHECK(!lookOn().sliceTones.own);
        CHECK(sliceFile(6) == sliceFile(0));
        r.key(kKeyTone);
        r.key(kTnScope);
        CHECK(!u.toneAll && u.tone == crush);
        r.press(3);
        r.key(kTnReset);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(lookOn().sliceTones.own == 1u << 3);
        CHECK(!toneOf(3).any());
        CHECK(sliceFile(3) == with + "/sample.wav");
        CHECK(sliceFile(4) != with + "/sample.wav");
        // New cuts: they were of the ones before.
        s_worker->rechop(ChopMode::Equal8);
        r.idle();
        r.run(100);
        CHECK(!lookOn().sliceTones.own);
        CHECK(lookOn().tone == crush);
        // Memory as good as full.
        hostPsramFree = 440 * 1024;
        r.press(1);
        r.key(kKeyTone);
        setTone(sweep);
        r.key(kTnApply);
        r.idle();
        r.run(100);
        CHECK(toneOf(1) == sweep);
        hostPsramFree = 8u * 1024 * 1024;
        s_worker->rechop(ChopMode::Equal16);
        r.idle();
        r.run(100);
    }
    // CHOP again: the edits were of other cuts.
    u.sliceSel = 0;
    r.key(kKeyEdit);
    r.idle();
    setValue({Obj::Item, kEvVol}, 40);
    r.run(300);
    r.idle();
    CHECK(snd().slice[0].any());
    r.key(kEdDone);
    r.key(2);
    r.idle();
    r.run(100);
    CHECK(!snd().slice[0].any());

    // A WAV as PITCH's instrument, and as the 808: from their lists, tuned by ear.
    r.tab(kTabPitch);
    r.tap(100, 54);
    CHECK(u.picker == Picker::Pitch && pickText(0).find("BROWSE THE CARD") != std::string::npos);
    CHECK(u.pickSel == 1 + u.view.pitch);
    const int epiano = u.view.pitch;
    encoderTurn(-u.pickSel);
    encoderClick();
    r.idle();
    CHECK(u.picker == Picker::Browse && u.browseFor == kPitch);
    r.shot(shots, "24_browse_pitch");
    take("Loop A");
    CHECK(u.picker == Picker::Browse);             // open for the next try
    CHECK(u.view.pitch != epiano && u.view.pitches[(size_t)u.view.pitch].name == "Loop A");
    take("odd");
    r.run(100);
    CHECK(u.toast.find("odd: ") == 0);
    CHECK(u.view.pitches[(size_t)u.view.pitch].name == "Loop A");   // it plays on
    r.tap(200, 220);
    hostPsramFree = 440 * 1024;                    // the memory as good as full
    s_worker->loadInstrument(kPitch, epiano);
    r.idle();
    CHECK(u.view.pitch == epiano);
    s_worker->loadInstrument(kPitch, (int)u.view.pitches.size() - 1);
    r.idle();
    const std::vector<ListEntry> pitched = u.view.pitches.all();
    CHECK(pitched[(size_t)u.view.pitch].name != pitched[(size_t)epiano].name);
    hostPsramFree = 200 * 1024;
    const int now = u.view.pitch;
    s_worker->loadInstrument(kPitch, epiano);
    r.idle();
    r.run(50);
    CHECK(u.view.pitch == now);
    CHECK(u.toast.find("not enough memory") != std::string::npos);
    hostPsramFree = 8u * 1024 * 1024;
    s_worker->loadInstrument(kPitch, epiano);
    r.idle();

    // REC SOUND: a take is PITCH's instrument, without the silence round it, and stays with the beat.
    {
        const std::string was = g_tools.take, sample = u.view.sampleName;
        g_tools.take = (sd / "crosspad/recordings/REC_003.wav").string();
        {
            std::vector<int16_t> d(3 * 44100);
            for (int i = 44100; i < 2 * 44100; ++i) d[i] = (int16_t)(12000 * std::sin(6.2831853 * 220.0 * i / 44100.0));
            SampleBuf b;
            b.data = d.data();
            b.frames = (uint32_t)d.size();
            CHECK(writeWav(g_tools.take.c_str(), b));
        }
        r.key(kKeySound);
        CHECK(u.tab == kTabRec && u.recPitch && u.focus == (Ref{Obj::Key, kRecTake}));
        r.run(3000);
        r.shot(shots, "33_rec_pitch");
        r.key(kRecTake);
        r.run(500);
        r.key(kRecSlicer);
        CHECK(u.recPitch);                         // not in the middle of a take
        r.key(kRecTake);
        r.idle();
        CHECK(u.tab == kTabPitch && u.view.sampleName == sample);
        CHECK(u.view.pitches[(size_t)u.view.pitch].name == "REC_003_PITCH");
        WavFile made;
        CHECK(openWav((sd / "crosspad/recordings/REC_003_PITCH.wav").string(), made));
        CHECK(made.frames > 44000 && made.frames < 47000);
        CHECK(fsys::exists(sd / "crosspad/recordings/REC_003.wav"));
        r.run(3000);
        r.shot(shots, "34_pitch_take");
        r.peak = 0;
        r.press(2, 200);
        CHECK(r.peak > 0.02f);
        saveBeat(false);
        r.idle();
        const std::string with = u.view.folder;
        s_worker->loadInstrument(kPitch, epiano);
        r.idle();
        s_worker->openBeat(with);
        r.idle();
        r.run(300);
        CHECK(u.view.pitches[(size_t)u.view.pitch].name == "REC_003_PITCH");
        s_worker->loadInstrument(kPitch, epiano);
        r.idle();
        r.tab(kTabRec);
        r.key(kRecSlicer);
        CHECK(!u.recPitch && u.tab == kTabRec);
        g_tools.take = was;
    }

    // Memory as full as a kit, a sample and two instruments leave it (440 kB on
    // the board): a pad, a take from the mics, a sample and a kit still go in.
    hostPsramFree = 440 * 1024;
    r.tab(kTabDrums);
    r.press(11);
    r.key(kKeySample);
    r.idle();
    CHECK(u.picker == Picker::Browse && u.browseFor == kDrums);
    take("Loop A");
    CHECK(u.view.padName[11] == "Loop A");
    CHECK(s_player->sampler().padNow(kDrums, 11).playable());
    r.tap(200, 220);
    r.tab(kTabRec);
    for (int i = 0; i < 4 && g_tools.in != crosspad::RecInput::Mic; ++i) r.key(kRecInput);
    CHECK(g_tools.in == crosspad::RecInput::Mic);
    s_padLogic->onPadPress(r.f.padManager, 4, 110);
    r.run(900);
    s_padLogic->onPadRelease(r.f.padManager, 4);
    r.idle();
    CHECK(fsys::exists(sd / "crosspad/recordings/REC_001_CLEAN.wav"));
    CHECK(s_player->sampler().padNow(kDrums, 4).playable());
    s_worker->loadKit(0);
    r.idle();
    for (int p = 0; p < 16; ++p) CHECK(s_player->sampler().padNow(kDrums, p).playable());
    // Under what the screen needs nothing more is taken, and it is said.
    hostPsramFree = 200 * 1024;
    r.tab(kTabDrums);
    r.press(11);
    r.key(kKeySample);
    r.idle();
    take("Loop A");
    CHECK(u.toast.find("not enough memory") != std::string::npos);
    CHECK(s_player->sampler().padNow(kDrums, 11).playable());   // the sound before stays
    r.tap(200, 220);
    hostPsramFree = 8u * 1024 * 1024;

    // A sequence's sound is its own: NEW and COPY take it along, what is changed after is changed there alone.
    {
        saveThen(After::NewBeat);
        r.idle();
        r.run(600);
        s_worker->loadKit(0);
        std::memset(snd().eq, 0, sizeof snd().eq);
        s_worker->loadSample((sd / "SAMPLES/Loop A.wav").string());
        r.idle();
        s_worker->rechop(ChopMode::Equal16);
        r.idle();
        r.run(200);
        CHECK(u.st.current == 0 && sliceCount() == 16);
        const std::string whole = sliceFile(0);
        auto heads = [] { return storeOf(s_player->sampler(), kSample)->slotCount() + storeOf(s_player->sampler(), kDrums)->slotCount(); };
        auto select = [&](uint8_t s) { cmd(CmdType::Select, s); r.run(100); CHECK(u.st.current == s); };
        auto apply = [&](int pad, const Tone& t, bool all) {
            r.tab(kTabSample);
            r.press((uint8_t)pad);
            r.key(kKeyTone);
            u.toneAll = all;
            setTone(t);
            r.key(kTnApply);
            r.idle();
            r.run(200);
        };
        Tone crush, drive;
        crush.v[kToneCrush] = 60;
        drive.v[kToneDrive] = 70;
        drive.v[kToneSpace] = 30;
        r.tab(kTabSeq);
        r.press(12);                               // B
        r.idle();
        CHECK(u.st.current == 1);
        r.run(300);
        const uint16_t alike = heads();
        apply(2, crush, false);
        CHECK(sliceFile(2, 1) != whole);
        CHECK(sliceFile(2, 0) == whole);
        CHECK(!u.view.look[0].sliceTones.own && u.view.look[1].sliceTones.own == 1u << 2);
        r.run(500);
        CHECK(heads() == alike + 1);               // one slice more in memory, not sixteen
        r.run(3000);
        r.shot(shots, "38_fx_seq_b");
        // Pads: the mix and EDIT.
        r.tab(kTabDrums);
        r.press(3);
        const auto kick = s_player->sampler().padNow(kDrums, 3, 0);
        r.key(kKeyEdit);
        r.idle();
        r.run(200);
        CHECK(editing() && editCuts());
        r.shot(shots, "39_edit_seq_b");
        setValue({Obj::Item, kEvPitch}, 7);
        r.key(kEdReverse);
        r.run(300);
        r.idle();
        onPowerBack(nullptr);
        CHECK(u.meta.sound[1].pads[3].semis == 7 && u.meta.sound[0].pads[3].semis == 0);
        CHECK(u.meta.sound[1].edit[3].reverse && !u.meta.sound[0].edit[3].any());
        CHECK(s_player->sampler().padNow(kDrums, 3, 0).layers[0].slot == kick.layers[0].slot);
        CHECK(s_player->sampler().padNow(kDrums, 3, 1).layers[0].slot != kick.layers[0].slot);
        // C from B, then FX on all of C; B as it was.
        r.tab(kTabSeq);
        r.press(12);
        r.idle();
        CHECK(u.st.current == 2);
        CHECK(sliceFile(2, 2) == sliceFile(2, 1));
        CHECK(s_player->sampler().padNow(kDrums, 3, 2).layers[0].slot == s_player->sampler().padNow(kDrums, 3, 1).layers[0].slot);
        const std::string crushed = sliceFile(2, 1);
        apply(0, drive, true);
        CHECK(sliceFile(2, 1) == crushed && sliceFile(0, 1) == whole && sliceFile(0, 0) == whole);
        CHECK(sliceFile(0, 2) != whole && sliceFile(2, 2) == sliceFile(0, 2));
        CHECK(!std::memcmp(u.view.look[0].wave, u.view.look[1].wave, 152) && std::memcmp(u.view.look[0].wave, u.view.look[2].wave, 152));
        // COPY over D, straight after a change nobody has built yet.
        r.tab(kTabMix);
        u.page = kPageEq;
        snd().eq[kSample][kEqLow] = -9;
        applyLevels();
        r.tab(kTabSeq);
        takeSound(2, 3);
        cmd(CmdType::CopySeq, 2, 3);
        s_worker->setTone(3, crush);               // over the copy, before the copy is done
        r.idle();
        r.run(200);
        CHECK(u.view.look[3].tone == crush && u.view.look[2].tone == drive);
        CHECK(sliceFile(0, 3) != sliceFile(0, 2) && u.meta.sound[3].eq[kSample][kEqLow] == -9 && u.meta.sound[1].eq[kSample][kEqLow] == 0);
        // Saved and opened: each as it was.
        s_player->setAudition(-1);
        select(0);
        Event ev{0, 0, 100, 0, 0};
        Cmd c;
        c.type = CmdType::SetStep;
        c.a = kDrums;
        c.ev = ev;
        s_engine->pushCmd(c);
        r.run(100);
        freshName();
        saveBeat(false);
        r.idle();
        r.run(100);
        CHECK(!beatUnsaved());
        const std::string with = u.view.folder;
        CHECK(fxFiles(with).size() == 2);
        saveThen(After::NewBeat);
        r.idle();
        r.run(600);
        CHECK(!u.view.look[1].sliceTones.own && !u.meta.sound[2].eq[kSample][kEqLow]);
        CHECK(!s_player->sampler().padNow(kSample, 0, 2).playable());
        s_worker->openBeat(with);
        r.idle();
        r.run(700);
        CHECK(u.view.look[1].sliceTones.own == 1u << 2 && u.view.look[2].tone == drive && u.view.look[3].tone == crush && !u.view.look[0].tone.any());
        CHECK(u.meta.sound[2].eq[kSample][kEqLow] == -9 && u.meta.sound[1].edit[3].reverse && !u.meta.sound[0].edit[3].any());
        CHECK(sliceFile(0, 0) == sliceFile(0, 1) && sliceFile(2, 1) != sliceFile(2, 0));
        CHECK(sliceFile(0, 2).rfind(with, 0) == 0 && sliceFile(0, 3).rfind(with, 0) == 0 && sliceFile(0, 2) != sliceFile(0, 3));
        CHECK(s_player->sampler().padNow(kDrums, 3, 1).layers[0].slot != s_player->sampler().padNow(kDrums, 3, 0).layers[0].slot);
        CHECK(s_player->sampler().padNow(kDrums, 3, 1).layers[0].slot == s_player->sampler().padNow(kDrums, 3, 2).layers[0].slot);
        CHECK(!beatUnsaved());
        saveBeat(false);                           // again over itself: what plays from the folder stays
        r.idle();
        CHECK(fxFiles(with).size() == 2 && s_player->sampler().padNow(kSample, 0, 2).playable());
        // An export of the chain goes through all of them.
        for (uint8_t s : {0, 1, 2, 3}) cmd(CmdType::ChainAdd, s, 1);
        r.run(100);
        s_worker->exportBeat(u.meta, 0);
        r.idle();
        CHECK(fsys::exists(with + "/export_01.wav"));
        cmd(CmdType::ChainClear);
        // While a chain runs FX stays on the sequence it was opened on, and its pads play that one's.
        cmd(CmdType::ChainAdd, 2, 1);
        cmd(CmdType::ChainAdd, 0, 1);
        r.run(100);
        select(2);
        r.tab(kTabSample);
        r.press(2);
        r.key(kKeyTone);
        r.idle();
        cmd(CmdType::Chain, 0, 1);
        cmd(CmdType::Play);
        bool went = false;
        for (int i = 0; i < 80 && !went; ++i) {
            r.run(100);
            went = u.st.current == 0;
        }
        CHECK(went);
        CHECK(seqOn() == 2 && lookOn().tone == drive);
        r.shot(shots, "40_fx_chain");
        cmd(CmdType::Stop);
        cmd(CmdType::ChainClear);
        onPowerBack(nullptr);
        r.run(200);
        select(0);
        CHECK(seqOn() == 0 && !lookOn().tone.any());
        // Eight sequences, each with FX of its own on all slices: more heads than there are places for.
        // Said, and every slice plays something.
        bool said = false;
        for (uint8_t s = 4; s < 8; ++s) {
            takeSound(0, s);
            cmd(CmdType::CopySeq, 0, s);
            Tone t;
            t.v[kToneDrive] = (int8_t)(10 * s);
            s_worker->setTone(s, t);
            r.idle();
            r.run(100);
            said = said || u.view.message.find("memory") != std::string::npos;
        }
        CHECK(said);
        for (uint8_t s = 0; s < 8; ++s)
            for (uint8_t p = 0; p < 16; ++p) CHECK(s_player->sampler().padNow(kSample, p, s).playable());
        CHECK(u.view.look[2].tone == drive);
        CHECK(sliceFile(0, 2) != sliceFile(0, 0));
        // Other cuts: over for all of them.
        s_worker->rechop(ChopMode::Equal8);
        r.idle();
        r.run(200);
        for (uint8_t s = 0; s < 8; ++s) CHECK(!u.view.look[s].sliceTones.own);
        // And with the memory nearly gone the sequences still open.
        hostPsramFree = 440 * 1024;
        s_worker->openBeat(with);
        r.idle();
        r.run(700);
        for (uint8_t s = 0; s < 4; ++s)
            for (uint8_t p = 0; p < 16; ++p) CHECK(s_player->sampler().padNow(kSample, p, s).playable());
        hostPsramFree = 8u * 1024 * 1024;
        s_worker->openBeat(u.view.folder);
        r.idle();
        r.run(1200);                               // adopted as saved
    }

    // The card refuses: said, and asking again goes on.
    fsys::remove_all(sd / "BEATS");
    text(sd / "BEATS", "not a folder");
    u.meta.level[kBass] = 50;
    saveThen(After::NewBeat);
    r.run(200);
    r.idle();
    CHECK(events(kDrums) == 1);
    saveThen(After::NewBeat);
    r.run(1000);
    CHECK(events(kDrums) == 0);

    lv_DestroyBeatFlow(root);
    r.run(100);
    std::printf(g_failed ? "%d checks failed\n" : "ok\n", g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);   // the worker's thread lives as long as the board
}
