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
    void key(int i) { const int n = keyCount(s_ui->tab); tap((2 * i + 1) * kW / n / 2, 180); }
    void tab(int i) { tap(i * kW / kTabCount + 22, 220); }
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
    void press(uint8_t pad, uint32_t ms = 60) {
        s_padLogic->onPadPress(f.padManager, pad, 110);
        run(ms);
        s_padLogic->onPadRelease(f.padManager, pad);
    }
    void shot(const char* dir, const char* name) {
        if (dir) lvgl_headless_write_png((std::string(dir) + "/" + name + ".png").c_str());
    }
};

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
    text(sd / "BEATS/BEAT_01/beat.json", "{\"format\":\"crosspad-beatflow\",\"name\":\"BEAT 01\"}");   // someone's

    Rig r;
    crosspad::setKitPathFsPrefix(sd.string());
    crosspad::PortableKitLoader kits(sd.string());
    auto& svc = crosspad::getPlatformServices();
    svc.kitManager = &kits;
    svc.setAudioModule(&g_audio);
    svc.sampleTools = &g_tools;
    g_tools.take = (sd / "crosspad/recordings/REC_001.wav").string();
    static guitest::FakeFwService fw;
    crosspad_gui::setFwViewService(&fw);

    lv_obj_t* root = lv_CreateBeatFlow(r.f.screen, nullptr);
    r.idle();
    r.run(3000);   // the toasts go
    Ui& u = *s_ui;

    // What the studio's apps left on the card.
    CHECK(u.view.kits.size() == 3 && u.view.kits[0].name == "NY GRIT");
    CHECK(u.view.basses.size() == 3 && u.view.basses[0].name == "808 MPC60 Click");
    CHECK(u.view.pitches.size() == 2 && u.view.pitches[0].name == "EPIANO Rhodes Maj7");
    CHECK(!u.view.samples.empty() && u.view.samples[0].name == "KIT HHB");
    CHECK(u.meta.name == "BEAT 02");               // BEAT 01 is not written over

    // The encoder gets to everything on every tab and back round.
    for (int t = 0; t < kTabCount; ++t)
        for (int page = 0; page < (t == kTabMix ? 4 : 1); ++page) {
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
    for (int x : {1, 32, 62})
        for (int y : {163, 198}) {
            r.tap(x, y);
            rec = !rec;
            CHECK((u.st.rec == kDrums) == rec);
        }
    cmd(CmdType::Stop);
    r.run(100);
    for (int t = 0; t < kTabCount; ++t)
        for (int y : {202, 238}) {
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

    // BĘBNY: the encoder's click records, its hold plays and stops.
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
    r.shot(shots, "1_bebny");
    encoderClick();
    r.run(50);
    CHECK(u.st.playing && u.st.rec < 0);
    encoderHold();
    r.run(50);
    CHECK(!u.st.playing);

    // CLEAR PAD: the snare goes, the rest stays. CLEAR ALL: a list, from the track to the beat.
    r.press(1);
    r.key(3);
    r.run(50);
    CHECK(events(kDrums) == 12);
    r.key(4);
    CHECK(u.picker == Picker::Clear && pickCount() == 4);
    r.shot(shots, "13_clear");
    r.tap(280, 220);                               // CZYŚĆ: the track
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
    r.slide(100, 15, 80);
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
    r.shot(shots, "2_rec_na_pad");
    r.tab(kTabDrums);
    CHECK(u.tab == kTabRec);                       // not away from a take
    s_padLogic->onPadRelease(r.f.padManager, 4);
    r.idle();
    CHECK(u.view.ownPads == 1u << 4 && u.view.padName[4] == "REC_001");
    CHECK(u.tab == kTabRec);                       // ready for the next pad

    // A pad emptied, and that is kept too.
    r.tab(kTabDrums);
    r.press(8);
    r.key(4);
    movePick(2);
    encoderClick();
    r.idle();
    CHECK(u.view.ownPads == (1u << 4 | 1u << 8) && u.view.padName[8] == "-");
    CHECK(!s_player->sampler().acked(kDrums)->pad[8].buf);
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
    const SoundSet* cut = s_player->sampler().acked(kSample);
    CHECK(cut->pad[3].buf && cut->pad[3].buf->file && cut->pad[3].buf->held < cut->pad[3].end - cut->pad[3].start + 1);
    s_engine->pushHit(Hit{kSample, SoundSet::kWhole, 110});
    r.run(1500);
    r.peak = 0;
    r.run(2000);
    CHECK(r.peak > 0.02f);                         // long past its head
    CHECK(s_player->sampler().wholeAt() > 3 * 44100);
    CHECK(s_player->sampler().starved() == 0);
    r.key(2);
    r.key(2);                                      // TNIJ AUTO: from its level, not its frames
    r.idle();
    CHECK(u.view.chopMode == ChopMode::Auto && u.view.slices.count == 16);
    s_worker->moveCut(2, 3000);
    r.run(300);
    CHECK(s_player->sampler().acked(kSample)->pad[2].buf->at == u.view.slices.start[2]);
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

    // Cut by hand: the sample plays, the pads cut it where it is.
    r.key(3);
    CHECK(u.handCut);
    r.run(500);
    r.press(9, 40);
    r.run(500);
    r.press(3, 40);
    r.run(300);
    r.shot(shots, "4_tnij_reka");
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
    r.key(1);                                      // UNDO: the chord, not the drums
    r.run(100);
    CHECK(events(kPitch) == 0 && events(kDrums) == 16);

    // SEKW.
    r.tab(kTabSeq);
    r.shot(shots, "6_sekw");

    // MIX: tracks, by finger and by encoder.
    r.tab(kTabMix);
    r.key(kPageTracks);
    r.idle();
    const uint32_t before = u.view.saveRev;
    r.slide(120, 70, 40);
    CHECK(u.meta.level[kDrums] < 70);
    r.tap(260, 70);
    r.run(50);
    CHECK(u.st.mute[kDrums]);
    r.tap(260, 70);
    r.shot(shots, "7_mix_sciezki");
    // The pads' own mixer.
    r.key(kPagePads);
    r.press(6);
    CHECK(u.drumSel == 6 && u.focus == (Ref{Obj::Item, (uint8_t)cellOfPad(6)}));
    encoderClick();
    encoderTurn(-6);
    encoderClick();
    CHECK(u.meta.pads[6].level == 70);
    r.tap(260, 45);                                // GŁOŚNOŚĆ → PAN
    r.turnTo({Obj::Item, (uint8_t)cellOfPad(6)});
    encoderClick();
    encoderTurn(4);
    encoderClick();
    CHECK(u.meta.pads[6].pan == 20 && u.meta.pads[6].level == 70);
    r.tap(260, 45);
    r.tap(260, 45);
    r.run(3000);
    r.shot(shots, "8_mix_pady");
    // MASTER.
    r.key(kPageMaster);
    r.turnTo({Obj::Item, kPress});
    encoderClick();
    encoderTurn(20);
    encoderClick();
    CHECK(u.meta.master.knob[kPress] == 75);
    r.shot(shots, "9_mix_master");
    r.tap(260, 45);
    CHECK(!u.meta.master.on);
    r.tap(260, 45);
    // Effects: as long as a pad or a finger is down, the encoder latches.
    r.key(kPageFx);
    s_padLogic->onPadPress(r.f.padManager, kFxStutter8, 100);
    r.down(40, 70);
    CHECK(s_player->master().fx() == (1u << kFxStutter8 | 1u << kFxEcho));
    r.shot(shots, "10_mix_efekty");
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
    r.tap(280, 15);
    CHECK(u.picker == Picker::Menu);
    r.shot(shots, "11_menu");
    r.tap(100, kListY + kRowH + 10);               // Nowy beat
    CHECK(u.confirm == Confirm::NewBeat);
    r.tap(240, 220);                               // TAK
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
    CHECK(events(kDrums) == 16 && events(kSample) == 2 && events(kBass) == 2);
    CHECK(u.view.hasSample && u.view.sampleName == "REC_001" && u.view.slices.count == 3);
    CHECK(u.view.ownPads == (1u << 4 | 1u << 8) && u.view.padName[4] == "REC_001");
    CHECK(!s_player->sampler().acked(kDrums)->pad[8].buf);
    CHECK(u.meta.pads[6].pan == 20 && u.meta.master.knob[kPress] == 75);
    CHECK(!beatUnsaved());

    // A Slicer kit with its own cuts, from the list; a file heard before it is taken.
    r.tab(kTabSample);
    r.tap(100, 45);
    CHECK(u.picker == Picker::Sample);
    encoderTurn(1);
    r.run(500);
    CHECK(g_tools.previews == 1);
    r.shot(shots, "12_lista");
    encoderTurn(-1);
    encoderClick();
    r.idle();
    CHECK(u.view.sampleName == "HHB" && u.view.slices.count == 16 && u.view.slices.start[1] == 5000);

    // A file from the card on a pad.
    r.tab(kTabMix);
    r.key(kPagePads);
    r.press(11);
    r.tap(100, 45);
    CHECK(u.picker == Picker::PadFile && pickCount() == 1);
    encoderClick();
    r.idle();
    CHECK(u.view.ownPads == (1u << 4 | 1u << 8 | 1u << 11));

    // The card refuses: said, and asking again goes on.
    fsys::remove_all(sd / "BEATS");
    text(sd / "BEATS", "not a folder");
    u.meta.level[kBass] = 50;
    saveThen(After::NewBeat);
    r.run(200);
    r.idle();
    CHECK(events(kDrums) == 16);
    saveThen(After::NewBeat);
    r.run(1000);
    CHECK(events(kDrums) == 0);

    lv_DestroyBeatFlow(root);
    r.run(100);
    std::printf(g_failed ? "%d checks failed\n" : "ok\n", g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);   // the worker's thread lives as long as the board
}
