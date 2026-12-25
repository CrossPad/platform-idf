// SPDX-License-Identifier: GPL-3.0-or-later
/* A player's way through Beat Flow, on the app itself: drums, a take, an 808,
 * a melody, the mix, the beat saved by itself and opened again. */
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
    int selected = 0, released = 0;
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
    bool preview(const std::string&, uint32_t, uint32_t, bool) override { return false; }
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

struct Rig {
    guitest::GuiFixture f;
    float peak = 0;
    /// @p ms of the board: audio, the pads' and the screen's time.
    void run(uint32_t ms) {
        static double due = 0;
        for (uint32_t t = 0; t < ms; t += 10) {
            f.clock.timeUs += 10000;
            f.advance(10);
            for (due += 441; due >= 64; due -= 64) {
                float out[128] = {};
                g_audio.node->mix(out, 64);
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
    CHECK(u.view.kits.size() == 2 && u.view.kits[0].name == "NY GRIT");
    CHECK(u.view.basses.size() == 3 && u.view.basses[0].name == "808 MPC60 Click");
    CHECK(u.view.pitches.size() == 2 && u.view.pitches[0].name == "EPIANO Rhodes Maj7");
    CHECK(!u.view.samples.empty() && u.view.samples[0].name == "KIT HHB");
    CHECK(u.meta.name == "BEAT 02");               // BEAT 01 is not written over

    // BĘBNY: the first screen, the encoder records.
    CHECK(u.tab == kTabDrums);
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

    // REC, straight to SLICER.
    encoderClick();
    setTab(kTabRec);
    r.run(200);
    CHECK(g_tools.selected == 1 && g_tools.in == crosspad::RecInput::Line);
    encoderClick();
    r.run(1500);
    r.shot(shots, "2_rec");
    setTab(kTabDrums);
    CHECK(u.tab == kTabRec);                       // not away from a take
    encoderClick();
    r.idle();
    CHECK(u.tab == kTabSample);
    CHECK(u.view.hasSample && u.view.slices.count == 16);
    CHECK(g_tools.released == 1);
    encoderClick();
    r.press(2);
    r.run(400);
    r.press(7);
    r.run(3000);
    CHECK(events(kSample) == 2);
    r.shot(shots, "3_slicer");
    encoderClick();

    // 808 and PITCH in one key.
    setTab(kTabBass);
    encoderClick();
    r.press(0, 500);
    r.run(200);
    r.press(4, 400);
    r.run(3000);
    CHECK(events(kBass) == 2);
    r.shot(shots, "4_808");
    encoderClick();
    setTab(kTabPitch);
    encoderClick();
    s_padLogic->onPadPress(r.f.padManager, 0, 100);   // a chord
    s_padLogic->onPadPress(r.f.padManager, 2, 100);
    s_padLogic->onPadPress(r.f.padManager, 4, 100);
    r.run(700);
    for (uint8_t p : {0, 2, 4}) s_padLogic->onPadRelease(r.f.padManager, p);
    r.run(3000);
    CHECK(events(kPitch) == 3);
    {
        Seq s;
        s_engine->readSeq(0, s);
        bool c[2] = {};                            // both play the key's root from pad 1
        for (int t = 0; t < 2; ++t)
            for (int i = 0; i < s.tracks[kBass + t].count; ++i) c[t] |= s.tracks[kBass + t].ev[i].id % 12 == 0;
        CHECK(c[0] && c[1]);
    }
    r.shot(shots, "5_pitch");
    encoderClick();
    tapAction(3);                                  // UNDO: the chord, not the drums
    r.run(100);
    CHECK(events(kPitch) == 0 && events(kDrums) == 16);

    // BEAT: the sequences, tapped again the mix.
    lv_obj_send_event(w.tabBtn[kTabButtons - 1], LV_EVENT_CLICKED, nullptr);
    CHECK(u.tab == kTabSeq);
    r.run(100);
    r.shot(shots, "6_sekw");
    lv_obj_send_event(w.tabBtn[kTabButtons - 1], LV_EVENT_CLICKED, nullptr);
    CHECK(u.tab == kTabMix);
    r.press(3);
    r.run(100);
    CHECK(u.st.mute[kPitch]);
    r.press(3);
    r.run(100);
    r.shot(shots, "7_mix");

    // Nothing on the card while it plays; saved by itself once stopped.
    CHECK(!fsys::exists(sd / "BEATS/BEAT_02"));
    cmd(CmdType::Stop);
    r.run(2500);
    r.idle();
    CHECK(fsys::exists(sd / "BEATS/BEAT_02/beat.json"));
    CHECK(fsys::exists(sd / "BEATS/BEAT_02/sample.wav"));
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
    u.confirm = Confirm::NewBeat;
    confirmYes();
    r.idle();
    r.run(1000);
    r.idle();
    CHECK(events(kDrums) == 0);
    CHECK(u.meta.name == "BEAT 03");
    r.run(3000);
    CHECK(!fsys::exists(sd / "BEATS/BEAT_03"));    // empty: not kept

    // The first beat again, with all it had -- even with its last save cut short.
    fsys::rename(sd / "BEATS/BEAT_02/beat.json", sd / "BEATS/BEAT_02/beat.json.bak");
    u.openNext = (sd / "BEATS/BEAT_02").string();
    saveThen(After::Open);
    r.idle();
    r.run(1000);
    r.idle();
    CHECK(u.meta.name == "BEAT 02" && u.meta.level[kBass] == 42);
    CHECK(events(kDrums) == 16 && events(kSample) == 2 && events(kBass) == 2);
    CHECK(u.view.hasSample && u.view.sampleName == "REC_001" && !beatUnsaved());

    // A Slicer kit with its own cuts.
    s_worker.loadSample(u.view.samples[0].path);
    r.run(200);
    r.idle();
    CHECK(u.view.sampleName == "HHB" && u.view.slices.count == 16 && u.view.slices.start[1] == 5000);
    setTab(kTabPitch);
    lv_obj_send_event(w.srcName, LV_EVENT_CLICKED, nullptr);
    openPicker(Picker::Pitch);
    r.run(3000);
    r.shot(shots, "8_wybor");
    closeOverlay();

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
