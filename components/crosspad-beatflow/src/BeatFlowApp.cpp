// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file BeatFlowApp.cpp
 * @brief Beat Flow: a beat in a few minutes on one loop -- drums, a chopped
 *        sample, an 808, a melody, eight sequences and a chain, saved to the card
 *        (FIRMWARE PROTO/crosspad-beatflow 2/BEATFLOW.md). The one app of the
 *        beatflow firmware kit.
 *
 * Its sounds are what the studio's apps make: the kits, the Recorder's takes,
 * the Slicer's kits, Pitch Play's instruments. Six tabs, always on screen:
 * BĘBNY, REC, SLICER, 808, PITCH, BEAT (the sequences; tapped again, the mix).
 * The pads change role with the tab; the encoder's click records (PLAY/STOP in BEAT),
 * its turn and hold depend on the tab; the power click stops, closes, steps
 * back. The sequencer runs inside the audio node (BeatEngine, sample-exact),
 * every sound plays from PSRAM (RamSampler), the card is the worker's
 * (BeatFlowWorker). This file is the screen, the pads, the encoder and the
 * LEDs, on an lv_timer on the LVGL thread.
 */

#if USE_LVGL

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>

#if defined(ESP_PLATFORM)
  #include <freertos/FreeRTOS.h>
  #include <freertos/semphr.h>
#else
  #include "FreeRTOS.h"
  #include "semphr.h"
#endif

#include <crosspad/app/AppRegistrar.hpp>
#include <crosspad/audio/IAudioModule.hpp>
#include <crosspad/audio/IAudioNode.hpp>
#include <crosspad/pad/IPadLogicHandler.hpp>
#include <crosspad/pad/PadManager.hpp>
#include <crosspad/platform/IClock.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/sampletools/ISampleTools.hpp>
#include <crosspad/pad/PadLedController.hpp>
#include <crosspad/settings/CrosspadSettings.hpp>
#include <crosspad/settings/ISettingsUI.hpp>
#include <crosspad/stm32/reg_map.h>

#include "crosspad-gui/components/app_icon.h"
#include "crosspad-gui/components/power_gesture.h"
#include "crosspad-gui/fw/IFwViewService.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad-gui/widgets/gui_helpers.h"

#include "lvgl.h"

#include "beatflow/BeatEngine.hpp"
#include "beatflow/BeatPlayer.hpp"
#include "BeatFlowWorker.hpp"

class App;

namespace {

using namespace beatflow;

constexpr const char* kPadLogicName = "BeatFlow";
constexpr uint32_t kTickMs = 33;
constexpr uint32_t kToastMs = 2500;
constexpr uint32_t kFlashMs = 90;           // a pad lit brighter after a hit
constexpr uint32_t kMaxRecMs = 20000;       // NAGRAJ IN stops itself here (the RAM's limit)

/* ── Palette (BEATFLOW.md, section 3) ─────────────────────────────────── */
constexpr uint32_t C_BG = 0x0B0C0E, C_BAR = 0x15171A, C_LINE = 0x24272C, C_TEXT = 0xE8E6E1, C_MUTED = 0x9A9DA3;
constexpr uint32_t C_DARK = 0x111111, C_BTN = 0x17191D, C_BTN_BD = 0x2C2F35, C_REC = 0xFF5A4E;
constexpr uint32_t C_DRUMS = 0xF2A93B, C_SNARE = 0x5B9BFF, C_HAT = 0xE8D44D, C_PERC = 0xA97BFF, C_FX = 0x45D19B;
constexpr uint32_t C_SAMPLE = 0xFF6B5A, C_BASS = 0x9C8CFF, C_SEQ = 0x6FD3FF, C_MIX = 0x3CC7B4, C_PITCH = 0xFF8AD8;

enum Tab : uint8_t { kTabDrums = 0, kTabRec, kTabSample, kTabBass, kTabPitch, kTabSeq, kTabMix, kTabCount };
constexpr uint32_t kTabAccent[kTabCount] = {C_DRUMS, C_REC, C_SAMPLE, C_BASS, C_PITCH, C_SEQ, C_MIX};
/* The tabs' buttons: the last is SEKW and MIX, one tap further. */
constexpr int kTabButtons = 6;
constexpr const char* kTabLabel[kTabButtons] = {"BĘBNY", "REC", "SLICER", "808", "PITCH", "BEAT"};
constexpr int buttonOf(Tab t) { return t < kTabSeq ? (int)t : kTabButtons - 1; }
constexpr uint32_t kTrackColor[kTracks] = {C_DRUMS, C_SAMPLE, C_BASS, C_PITCH};
constexpr const char* kTrackName[kTracks] = {"BĘBNY", "SLICER", "808", "PITCH"};
/// The track a tab's pads play; -1 where they do not. REC's play the last take, cut.
constexpr int trackOf(uint8_t tab) {
    return tab == kTabDrums ? kDrums : tab == kTabRec || tab == kTabSample ? kSample : tab == kTabBass ? kBass
           : tab == kTabPitch ? kPitch : -1;
}
constexpr uint32_t kAutosaveMs = 2000;      // stopped and untouched this long: the beat is saved

constexpr const char* kDrumLabel[16] = {"KICK",  "SNARE", "CLAP",  "RIM",   "KICK 2", "SNARE 2", "HAT",   "OPEN HAT",
                                        "KICK 3", "GHOST", "HAT 2", "PERC", "TOM L",  "TOM H",   "CRASH", "FX"};
constexpr uint32_t kDrumColor[16] = {C_DRUMS, C_SNARE, C_SNARE, C_SNARE, C_DRUMS, C_SNARE, C_HAT, C_HAT,
                                     C_DRUMS, C_SNARE, C_HAT,   C_PERC,  C_PERC,  C_PERC,  C_FX,  C_FX};
constexpr const char* kSeqNames[] = {"", "INTRO", "ZWROTKA", "REFREN", "BRIDGE", "BREAK", "DROP", "OUTRO"};
constexpr const char* kScaleName[] = {"moll", "dur", "dorycka", "penta moll"};
constexpr const char* kNoteName[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
constexpr const char* kQuantName[] = {"Q OFF", "Q 1/8", "Q 1/16", "Q 1/16T"};
constexpr const char* kChopName[] = {"CHOP 16", "CHOP 8", "CHOP AUTO"};

/* ── The engine, the node, the worker ─────────────────────────────────── */

BeatEngine* s_engine = nullptr;
BeatPlayer* s_player = nullptr;
Worker s_worker;
std::atomic<uint32_t> s_rate{0};

class BeatNode : public crosspad::IAudioNode {
public:
    const char* name() const override { return "Beat Flow"; }
    bool isGenerator() const override { return true; }
    void onPrepare(uint32_t, uint32_t sampleRate) override { s_rate.store(sampleRate, std::memory_order_relaxed); }
    void mix(float* out, uint32_t frames) override {
        const uint32_t r = s_rate.load(std::memory_order_relaxed);
        if (r && r != applied_) {
            s_player->setRate(r);
            applied_ = r;
        }
        s_player->render(out, frames);
    }

private:
    uint32_t applied_ = 0;
};
BeatNode* s_node = nullptr;

/* ── Pads → engine (at once) and → screen (a ring) ────────────────────── */

std::atomic<uint8_t> s_tabNow{kTabDrums};
std::atomic<bool> s_padsToScreen{false};   // CZYŚĆ PAD / KOPIUJ: the pads choose, they do not play
std::atomic<uint8_t> s_scale{0}, s_root{36}, s_pitchRoot{60};
std::atomic<uint16_t> s_heldNote[16];         // the track << 8 | the note a held pad plays
SemaphoreHandle_t s_padLock = nullptr;     // the pads' producers: STM task, HIL verbs

struct PadEv {
    uint8_t pad;
    uint8_t vel;   // 0: release
};
constexpr int kPadRing = 32;
PadEv s_padRing[kPadRing];
int s_padHead = 0, s_padTail = 0;          // under s_padLock

uint32_t nowMs() { return static_cast<uint32_t>(crosspad::getClock().getTimeUs() / 1000); }

void pushPadEv(uint8_t pad, uint8_t vel) {
    const int next = (s_padHead + 1) % kPadRing;
    if (next != s_padTail) {
        s_padRing[s_padHead] = {pad, vel};
        s_padHead = next;
    }
}

/// @p pad's note on 808 or PITCH: one scale and key for both, so they agree.
uint8_t noteForPad(uint8_t track, uint8_t pad) {
    const auto& root = track == kPitch ? s_pitchRoot : s_root;
    return scaleNote(static_cast<Scale>(s_scale.load(std::memory_order_relaxed)), root.load(std::memory_order_relaxed), pad);
}

class BeatPadLogic : public crosspad::IPadLogicHandler {
public:
    void onActivate(crosspad::PadManager&) override {}
    void onDeactivate(crosspad::PadManager& pm) override {
        for (uint8_t i = 0; i < 16; ++i) pm.setPadColor(i, crosspad::RgbColor(0, 0, 0));
    }
    void onPadPress(crosspad::PadManager&, uint8_t pad, uint8_t velocity) override {
        if (pad >= 16 || !s_engine) return;
        const uint8_t vel = velocity ? velocity : 1;
        xSemaphoreTake(s_padLock, portMAX_DELAY);
        if (!s_padsToScreen.load()) {
            const int track = trackOf(s_tabNow.load());
            if (track == kBass || track == kPitch) {
                const uint8_t note = noteForPad((uint8_t)track, pad);
                s_heldNote[pad].store((uint16_t)(track << 8 | note));
                s_engine->pushHit(Hit{(uint8_t)track, note, vel});
            } else if (track >= 0) {
                s_engine->pushHit(Hit{(uint8_t)track, pad, vel});
            }
        }
        pushPadEv(pad, vel);
        xSemaphoreGive(s_padLock);
    }
    void onPadRelease(crosspad::PadManager&, uint8_t pad) override {
        if (pad >= 16 || !s_engine) return;
        xSemaphoreTake(s_padLock, portMAX_DELAY);
        const uint16_t held = s_heldNote[pad].exchange(0);
        if (held) s_engine->pushHit(Hit{(uint8_t)(held >> 8), (uint8_t)held, 0});
        pushPadEv(pad, 0);
        xSemaphoreGive(s_padLock);
    }
    void onPadPressure(crosspad::PadManager&, uint8_t, uint8_t) override {}
};
std::shared_ptr<BeatPadLogic> s_padLogic;

/* ── Screen state (LVGL thread) ───────────────────────────────────────── */

enum class RecIn : uint8_t { Off, Recording, Waiting };
enum class Picker : uint8_t { None, Kit, Bass, Pitch, Sample, Beat, Settings };
/// What waits for the beat to be on the card.
enum class After : uint8_t { None, NewBeat, Open, Leave };
enum class Confirm : uint8_t { None, NewBeat, Leave };

struct Ui {
    Tab tab = kTabDrums;
    bool alt = false;            // the hold's mode: BPM (BĘBNY), cut (SAMPLE), key (BAS)
    bool swallowEnter = false;   // the click LVGL sends after a long press
    bool copyArmed = false;
    // The encoder's pad: the one the turn moves to (BĘBNY, BAS; SAMPLE's is its slice).
    int seqSel = 0, sliceSel = 0, mixSel = 0, drumFocus = 0;
    int noteFocus[2] = {};       // 808, PITCH
    BeatMeta meta;
    RecIn recIn = RecIn::Off;
    crosspad::RecInput recSrc = crosspad::RecInput::Line;
    uint32_t recStart = 0;
    float peak = 0;              // REC's meter, falling
    Picker picker = Picker::None;
    int pickSel = 0;
    Confirm confirm = Confirm::None;
    uint32_t toastUntil = 0, toastRev = 0;
    // Saving (autosave()): keys of what the beat is made of (saveKey()).
    uint32_t savedKey = 0, askedKey = 0, seenKey = 0, seenAt = 0;
    uint32_t adoptAt = 1;        // != 0: from then on what is there counts as saved (a beat opened, a new one)
    uint32_t saveRev = 0;
    bool saving = false;
    After after = After::None;
    std::string openNext;
    Worker::View view;
    BeatEngine::Status st;
    uint32_t seqGen = 0xFFFFFFFF;
    int seqCur = -1;
    uint16_t step = 0xFFFF;
    uint32_t flashAt[16] = {};
    uint32_t leds[16] = {};
    bool ledsStale = true;
    uint32_t contentKey = 0;     // what the tab's content was built from
    // Freezes handed to the engine: held until it lets go, then back to the worker.
    const FrozenAudio* frozenHeld[kTracks] = {};
    bool frozenSeen[kTracks] = {};
    const FrozenAudio* frozenRetired[kTracks] = {};
};
Ui* s_ui = nullptr;
Seq* s_seq = nullptr;            // the sequence on screen, a copy (PSRAM)

struct Widgets {
    lv_obj_t *root, *input;
    lv_obj_t *recBadge, *recLbl, *bpm, *dots, *dot[4], *seqLbl, *voices;
    lv_obj_t *srcName, *srcInfo, *content, *toast;
    lv_obj_t *actBtn[4], *actLbl[4], *tabBtn[kTabButtons], *tabLbl[kTabButtons];
    lv_obj_t *recSrc, *recTime, *recBar;
    lv_obj_t *grid[6];
    int nGrids;
    lv_obj_t *mixBar[kTracks], *mixDb[kTracks], *mixM[kTracks], *mixS[kTracks], *mixZ[kTracks], *mixRow[kTracks];
    lv_obj_t *hint;
    lv_obj_t *overlay, *ovTitle, *ovRows[7], *ovHint;
};
Widgets w{};
lv_group_t* s_group = nullptr;
lv_group_t* s_prevGroup = nullptr;
lv_timer_t* s_timer = nullptr;
uint32_t s_backToken = 0;

/* ── Small helpers ────────────────────────────────────────────────────── */

lv_obj_t* box(lv_obj_t* parent) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

void bg(lv_obj_t* o, uint32_t c) {
    lv_obj_set_style_bg_color(o, lv_color_hex(c), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

void row(lv_obj_t* o, int32_t gap, lv_flex_align_t cross) {
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, cross, cross);
    lv_obj_set_style_pad_column(o, gap, 0);
}

lv_obj_t* label(lv_obj_t* parent, const char* text, const lv_font_t* font, uint32_t color) {
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

void setText(lv_obj_t* l, const char* t) {
    if (l && std::strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

void show(lv_obj_t* o, bool on) {
    if (!o) return;
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

uint32_t dim(uint32_t c, int div) {
    return (((c >> 16) & 0xFF) / div) << 16 | (((c >> 8) & 0xFF) / div) << 8 | ((c & 0xFF) / div);
}

void rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color, int32_t radius = 0) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

void cmd(CmdType t, uint8_t a = 0, uint8_t b = 0, float f = 0.0f, const char* text = nullptr) {
    Cmd c;
    c.type = t;
    c.a = a;
    c.b = b;
    c.f = f;
    if (text) std::strncpy(c.text, text, sizeof c.text - 1);
    if (!s_engine->pushCmd(c)) std::printf("[BeatFlow] command ring full\n");
}

void toast(const char* text) {
    if (!w.toast) return;
    setText(w.toast, text);
    show(w.toast, true);
    s_ui->toastUntil = nowMs() + kToastMs;
}

std::string noteName(int note) {
    char b[16];
    std::snprintf(b, sizeof b, "%s%d", kNoteName[note % 12], note / 12 - 2);
    return b;
}

uint8_t scaleSteps(Scale s) { return s == Scale::MinorPenta ? 5 : 7; }

/// What REC records from, as the screen names it.
const char* recSrcName(crosspad::RecInput in) {
    switch (in) {
        case crosspad::RecInput::Mic: return "MIC";
        case crosspad::RecInput::Usb: return "USB (komputer)";
        case crosspad::RecInput::MicLine: return "MIC + LINE";
        default: return "LINE IN";
    }
}

crosspad::ISampleTools* tools() { return crosspad::getPlatformServices().sampleTools; }

void applyLevels() {
    for (uint8_t t = 0; t < kTracks; ++t) s_player->setLevel(t, s_ui->meta.level[t] / 100.0f);
}

/// The key moves for 808 and PITCH together.
void applyKey() {
    const BeatMeta& m = s_ui->meta;
    s_scale.store((uint8_t)m.scale);
    s_root.store(m.root);
    s_pitchRoot.store((uint8_t)std::min(m.root + 12 * m.pitchOct, 96));
}

/// The melodic tab's track, and its place in the arrays of two.
uint8_t noteTrack() { return s_ui->tab == kTabPitch ? kPitch : kBass; }
int noteIndex() { return s_ui->tab == kTabPitch ? 1 : 0; }
uint8_t noteRoot() { return (noteTrack() == kPitch ? s_pitchRoot : s_root).load(); }

/// The input REC stands on, metered from now on.
void selectRecInput() {
    crosspad::ISampleTools* t = tools();
    if (!t) { toast("brak wejścia audio w tym firmware"); return; }
    if (s_ui->recSrc == crosspad::RecInput::Usb && !t->inputAvailable(crosspad::RecInput::Usb)) {
        t->releaseInput();
        toast("USB: włącz MIDI + AUDIO w ustawieniach");
        return;
    }
    if (!t->selectInput(s_ui->recSrc)) toast("to wejście jest zajęte");
}

void nextRecInput(int d) {
    static constexpr crosspad::RecInput kInputs[] = {crosspad::RecInput::Line, crosspad::RecInput::Mic,
                                                     crosspad::RecInput::MicLine, crosspad::RecInput::Usb};
    Ui& u = *s_ui;
    if (u.recIn != RecIn::Off) return;
    int at = 0;
    for (int i = 0; i < 4; ++i)
        if (kInputs[i] == u.recSrc) at = i;
    u.recSrc = kInputs[(at + d + 4) % 4];
    selectRecInput();
}

void setTab(Tab t);
void openPicker(Picker p);
void closeOverlay();

/* ── Drawing the grids (one object, one draw callback) ─────────────────── */

struct Lane {
    uint8_t track, id;
    const char* name;
    uint32_t color;
};
Lane s_lanes[4];
int s_laneCount = 0;

uint16_t steps() { return (uint16_t)(s_seq->bars * 16); }

uint32_t stepBg(uint16_t step, uint16_t n) {
    if (s_ui->st.playing && step == s_ui->step % n) return 0x3A3B3E;
    return (step / 4) % 2 == 0 ? 0x14161A : 0x0F1013;
}

void laneDraw(lv_event_t* e) {
    lv_obj_t* obj = lv_event_get_target_obj(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    const Lane& ln = s_lanes[(intptr_t)lv_event_get_user_data(e)];
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const uint16_t n = steps();
    const int32_t cw = lv_area_get_width(&c) / n;
    bool hit[64] = {};
    const EventList& list = s_seq->tracks[ln.track];
    for (uint16_t i = 0; i < list.count; ++i) {
        const Event& ev = list.ev[i];
        if (ln.track == kSample || ev.id == ln.id) hit[std::min<int>(ev.tick / (kPpq / 4), n - 1)] = true;
    }
    for (uint16_t i = 0; i < n; ++i) {
        const int32_t x = c.x1 + i * cw;
        rect(layer, x, c.y1, x + cw - 1, c.y2, stepBg(i, n));
        if (hit[i]) rect(layer, x + (cw > 4 ? 2 : 1), c.y1 + 4, x + cw - (cw > 4 ? 3 : 1), c.y2 - 4, ln.color, 1);
    }
}

void waveDraw(lv_event_t* e) {
    lv_obj_t* obj = lv_event_get_target_obj(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const Worker::View& v = s_ui->view;
    const int32_t wd = lv_area_get_width(&c), h = lv_area_get_height(&c), mid = c.y1 + h / 2;
    if (!v.hasSample || !v.sampleFrames) return;
    auto xOf = [&](uint32_t frame) { return c.x1 + (int32_t)((uint64_t)frame * wd / v.sampleFrames); };
    const int sel = s_ui->sliceSel;
    if (sel < v.slices.count) rect(layer, xOf(v.slices.start[sel]), c.y1, xOf(v.slices.endOf(sel)) - 1, c.y2, 0x2A1A18);
    const int cols = (int)sizeof v.wave;
    for (int i = 0; i < cols; ++i) {
        const int32_t x = c.x1 + i * wd / cols;
        const uint32_t frame = (uint32_t)((uint64_t)v.sampleFrames * i / cols);
        const bool inSel = sel < v.slices.count && frame >= v.slices.start[sel] && frame < v.slices.endOf(sel);
        const int32_t bh = 2 + v.wave[i] * (h - 6) / 100;
        rect(layer, x, mid - bh / 2, x + 1, mid + bh / 2, inSel ? C_SAMPLE : 0x8A8D93);
    }
    for (int i = 1; i < v.slices.count; ++i) {
        const int32_t x = xOf(v.slices.start[i]);
        rect(layer, x, c.y1, x, c.y2, i == sel || i == sel + 1 ? C_SAMPLE : 0x3E4148);
    }
}

void rollDraw(lv_event_t* e) {
    lv_obj_t* obj = lv_event_get_target_obj(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const Scale scale = s_ui->meta.scale;
    const uint8_t rows = scaleSteps(scale) + 1;   // the scale and its octave
    const int32_t rh = (lv_area_get_height(&c) + 1) / rows;
    const uint16_t n = steps();
    const int32_t cw = lv_area_get_width(&c) / n;
    for (uint8_t r = 0; r < rows; ++r) {
        const uint8_t pad = rows - 1 - r;   // the top row is the highest
        const int32_t y1 = c.y1 + r * rh, y2 = y1 + rh - 2;
        const bool root = scaleIsRoot(scale, pad);
        for (uint16_t s = 0; s < n; ++s) {
            const int32_t x = c.x1 + s * cw;
            const bool head = s_ui->st.playing && s == s_ui->step % n;
            rect(layer, x, y1, x + cw - 1, y2, head ? 0x2A2B30 : root ? 0x17161F : 0x101114);
        }
    }
    const EventList& list = s_seq->tracks[noteTrack()];
    const uint32_t color = kTrackColor[noteTrack()];
    const uint8_t steps0 = scaleSteps(scale);
    for (uint16_t i = 0; i < list.count; ++i) {
        const Event& ev = list.ev[i];
        // The row of the note's degree; a note an octave or more up is drawn lighter.
        int pad = -1;
        for (uint8_t p = 0; p < 16; ++p)
            if (scaleNote(scale, noteRoot(), p) == ev.id) { pad = p; break; }
        if (pad < 0) continue;
        const uint8_t r0 = pad == steps0 ? steps0 : pad % steps0;
        const uint8_t r = rows - 1 - r0;
        const int32_t y1 = c.y1 + r * rh, y2 = y1 + rh - 2;
        const int32_t x1 = c.x1 + (int32_t)ev.tick * cw * 4 / kPpq;
        const int32_t x2 = std::min<int32_t>(c.x2, x1 + std::max<int32_t>(cw - 1, (int32_t)ev.len * cw * 4 / kPpq - 1));
        rect(layer, x1, y1, x2, y2, pad > steps0 ? 0xFFFFFF : color, 1);
    }
}

/* ── Tab contents ─────────────────────────────────────────────────────── */

constexpr int32_t kInnerW = 304;

void addGrid(lv_obj_t* o) {
    if (w.nGrids < 6) w.grid[w.nGrids++] = o;
}

void chooseLanes() {
    /* The encoder's pad first, then the two pads this sequence plays most
     * (else the kick, the snare, the hat), in pad order; the sample last. */
    uint16_t count[16] = {};
    const EventList& d = s_seq->tracks[kDrums];
    for (uint16_t i = 0; i < d.count; ++i) if (d.ev[i].id < 16) ++count[d.ev[i].id];
    uint8_t pick[3] = {(uint8_t)s_ui->drumFocus, 0, 0};
    int got = 1;
    auto taken = [&](int p) {
        for (int j = 0; j < got; ++j) if (pick[j] == p) return true;
        return false;
    };
    while (got < 3) {
        int best = -1;
        for (int p = 0; p < 16; ++p)
            if (!taken(p) && count[p] && (best < 0 || count[p] > count[best])) best = p;
        if (best < 0) break;
        pick[got++] = (uint8_t)best;
    }
    for (uint8_t def : {0, 1, 6, 2, 3}) {
        if (got == 3) break;
        if (!taken(def)) pick[got++] = def;
    }
    std::sort(pick, pick + 3);
    for (int k = 0; k < 3; ++k) s_lanes[k] = Lane{kDrums, pick[k], kDrumLabel[pick[k]], kDrumColor[pick[k]]};
    s_lanes[3] = Lane{kSample, 0, "SLICER", C_SAMPLE};
    s_laneCount = 4;
}

void buildSeq(lv_obj_t* p) {
    const auto& st = s_ui->st;
    lv_obj_t* grid = box(p);
    lv_obj_set_size(grid, kInnerW, 72);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, 4, 0);
    lv_obj_set_style_pad_row(grid, 4, 0);
    BeatEngine::SeqInfo tmp;
    for (uint8_t i = 0; i < kSeqs; ++i) {
        s_engine->readSeqInfo(i, tmp);
        const bool used = tmp.used, play = i == st.current, queued = i == st.queued, sel = i == s_ui->seqSel;
        lv_obj_t* slot = box(grid);
        lv_obj_set_size(slot, (kInnerW - 12) / 4, 34);
        lv_obj_set_style_radius(slot, 4, 0);
        bg(slot, play ? C_SEQ : used ? 0x16242D : 0x111214);
        lv_obj_set_style_border_width(slot, queued || sel ? 2 : 1, 0);
        lv_obj_set_style_border_color(
            slot, lv_color_hex(queued ? C_SEQ : sel ? 0xFFFFFF : used ? 0x24414F : 0x2A2D32), 0);
        const uint32_t fg = play ? C_DARK : used ? 0xCDEEFF : 0x5D6066;
        char letter[2] = {(char)('A' + i), 0};
        lv_obj_align(label(slot, letter, &lv_font_montserrat_14, fg), LV_ALIGN_TOP_LEFT, 5, 2);
        if (used) {
            char len[12];
            std::snprintf(len, sizeof len, "%uT", tmp.bars);
            lv_obj_align(label(slot, len, &lv_font_montserrat_10, fg), LV_ALIGN_TOP_RIGHT, -5, 4);
        }
        lv_obj_align(label(slot, used ? tmp.name : "", &lv_font_montserrat_10, fg), LV_ALIGN_BOTTOM_LEFT, 5, -3);
    }
    lv_obj_t* chain = box(p);
    lv_obj_set_size(chain, kInnerW, LV_SIZE_CONTENT);
    row(chain, 3, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_flex_flow(chain, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_top(chain, 4, 0);
    lv_obj_set_style_pad_row(chain, 3, 0);
    label(chain, st.chainOn ? "ŁAŃCUCH " LV_SYMBOL_PLAY : "ŁAŃCUCH", &lv_font_montserrat_10, st.chainOn ? C_SEQ : C_MUTED);
    ChainStep steps[kChainMax];
    const uint8_t len = s_engine->readChain(steps);
    if (!len) label(chain, "pusty: przytrzymaj gałkę, by dodać sekwencję", &lv_font_montserrat_10, 0x5D6066);
    for (uint8_t i = 0; i < len; ++i) {
        const bool cur = st.chainOn && i == st.chainPos;
        lv_obj_t* chip = box(chain);
        lv_obj_set_size(chip, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(chip, 4, 0);
        lv_obj_set_style_pad_ver(chip, 2, 0);
        lv_obj_set_style_radius(chip, 3, 0);
        bg(chip, cur ? C_SEQ : 0x1B1D21);
        char b[24];
        std::snprintf(b, sizeof b, "%c×%u", 'A' + steps[i].seq, steps[i].repeats);
        label(chip, b, &lv_font_montserrat_10, cur ? C_DARK : 0xCDEEFF);
    }
    w.hint = label(p, "SEKW jeszcze raz: MIX · pady 1-8 kolejka, 9-12 mute",
                   &lv_font_montserrat_10, 0x5D6066);
    lv_label_set_long_mode(w.hint, LV_LABEL_LONG_DOT);
    lv_obj_set_width(w.hint, kInnerW);
}

void buildDrums(lv_obj_t* p) {
    chooseLanes();
    for (int i = 0; i < s_laneCount; ++i) {
        lv_obj_t* r = box(p);
        lv_obj_set_size(r, kInnerW, 20);
        row(r, 0, LV_FLEX_ALIGN_CENTER);
        const bool focus = s_lanes[i].track == kDrums && s_lanes[i].id == s_ui->drumFocus;
        lv_obj_t* l = label(r, s_lanes[i].name, &lv_font_montserrat_10, focus ? C_DARK : s_lanes[i].color);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l, 46);
        if (focus) {
            bg(l, s_lanes[i].color);
            lv_obj_set_style_radius(l, 3, 0);
            lv_obj_set_style_pad_left(l, 2, 0);
        }
        lv_obj_t* g = box(r);
        lv_obj_set_size(g, 256, 20);
        lv_obj_add_event_cb(g, laneDraw, LV_EVENT_DRAW_MAIN, (void*)(intptr_t)i);
        addGrid(g);
    }
    w.hint = label(p, "", &lv_font_montserrat_10, C_MUTED);
}

void buildSample(lv_obj_t* p) {
    lv_obj_t* nums = box(p);
    lv_obj_set_size(nums, kInnerW, 12);
    row(nums, 0, LV_FLEX_ALIGN_CENTER);
    const int count = s_ui->view.slices.count ? s_ui->view.slices.count : 16;
    for (int i = 1; i <= 16; ++i) {
        char b[12];
        std::snprintf(b, sizeof b, "%d", i);
        lv_obj_t* l = label(nums, i <= count ? b : "", &lv_font_montserrat_10,
                            i - 1 == s_ui->sliceSel ? C_SAMPLE : C_MUTED);
        lv_obj_set_width(l, kInnerW / 16);
    }
    lv_obj_t* wv = box(p);
    lv_obj_set_size(wv, kInnerW, 70);
    bg(wv, 0x101114);
    lv_obj_set_style_radius(wv, 3, 0);
    lv_obj_add_event_cb(wv, waveDraw, LV_EVENT_DRAW_MAIN, nullptr);
    addGrid(wv);
    if (!s_ui->view.hasSample) {
        lv_obj_t* empty = label(wv, "nagraj w REC albo wybierz PLIK", &lv_font_montserrat_14, C_MUTED);
        lv_obj_center(empty);
    }
    w.hint = label(p, "", &lv_font_montserrat_10, C_MUTED);
}

/// REC: what it listens to, how loud it is, how long the take is.
void buildRec(lv_obj_t* p) {
    lv_obj_t* r = box(p);
    lv_obj_set_size(r, kInnerW, 24);
    row(r, 8, LV_FLEX_ALIGN_CENTER);
    label(r, "WEJŚCIE", &lv_font_montserrat_10, C_MUTED);
    w.recSrc = label(r, "", &lv_font_montserrat_16, C_TEXT);
    w.recBar = lv_bar_create(p);
    lv_obj_remove_style_all(w.recBar);
    lv_obj_set_size(w.recBar, kInnerW, 22);
    lv_bar_set_range(w.recBar, 0, 100);
    bg(w.recBar, 0x1D1F23);
    lv_obj_set_style_radius(w.recBar, 4, 0);
    lv_obj_set_style_bg_opa(w.recBar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(w.recBar, 4, LV_PART_INDICATOR);
    w.recTime = label(p, "", &lv_font_montserrat_16, C_TEXT);
    w.hint = label(p, "", &lv_font_montserrat_10, C_MUTED);
}

void buildNotes(lv_obj_t* p) {
    const Scale scale = s_ui->meta.scale;
    const uint8_t rows = scaleSteps(scale) + 1;
    const int32_t rh = rows == 8 ? 12 : 16;
    const int32_t h = rows * rh;
    lv_obj_t* r = box(p);
    lv_obj_set_size(r, kInnerW, h);
    row(r, 0, LV_FLEX_ALIGN_START);
    lv_obj_t* names = box(r);
    lv_obj_set_size(names, 48, h);
    lv_obj_set_flex_flow(names, LV_FLEX_FLOW_COLUMN);
    for (int d = rows - 1; d >= 0; --d) {
        const std::string n = noteName(scaleNote(scale, noteRoot(), (uint8_t)d));
        // The row the encoder's pad plays (its degree; pads past the octave share the rows).
        const int f = s_ui->noteFocus[noteIndex()], steps0 = scaleSteps(scale);
        const bool focus = d == (f == steps0 ? steps0 : f % steps0);
        lv_obj_t* l = label(names, n.c_str(), &lv_font_montserrat_10,
                            focus ? C_DARK : scaleIsRoot(scale, (uint8_t)d) ? kTrackColor[noteTrack()] : C_MUTED);
        lv_obj_set_height(l, rh);
        lv_obj_set_width(l, 44);
        if (focus) {
            bg(l, kTrackColor[noteTrack()]);
            lv_obj_set_style_radius(l, 2, 0);
            lv_obj_set_style_pad_left(l, 2, 0);
        }
    }
    lv_obj_t* g = box(r);
    lv_obj_set_size(g, 256, h);
    lv_obj_add_event_cb(g, rollDraw, LV_EVENT_DRAW_MAIN, nullptr);
    addGrid(g);
    w.hint = nullptr;
}

void buildMix(lv_obj_t* p) {
    for (uint8_t i = 0; i < kTracks; ++i) {
        lv_obj_t* r = box(p);
        w.mixRow[i] = r;
        lv_obj_set_size(r, kInnerW, 20);
        row(r, 6, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_radius(r, 4, 0);
        lv_obj_set_style_pad_hor(r, 4, 0);
        lv_obj_t* n = label(r, kTrackName[i], &lv_font_montserrat_14, kTrackColor[i]);
        lv_obj_set_width(n, 62);
        lv_obj_t* bar = lv_bar_create(r);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 118, 8);
        lv_bar_set_range(bar, 0, 100);
        bg(bar, 0x1D1F23);
        lv_obj_set_style_radius(bar, 4, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(kTrackColor[i]), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(bar, 4, LV_PART_INDICATOR);
        w.mixBar[i] = bar;
        w.mixDb[i] = label(r, "", &lv_font_montserrat_14, C_MUTED);
        lv_obj_set_width(w.mixDb[i], 30);
        lv_obj_set_style_text_align(w.mixDb[i], LV_TEXT_ALIGN_RIGHT, 0);
        for (int k = 0; k < 3; ++k) {
            lv_obj_t* m = box(r);
            lv_obj_set_size(m, 20, 18);
            lv_obj_set_style_radius(m, 4, 0);
            bg(m, 0x1B1D21);
            static const char* const kBox[3] = {"M", "S", "Z"};
            lv_obj_center(label(m, kBox[k], &lv_font_montserrat_14, 0x8A8D93));
            (k == 0 ? w.mixM : k == 1 ? w.mixS : w.mixZ)[i] = m;
        }
    }
    w.hint = label(p, "", &lv_font_montserrat_10, C_MUTED);
}

/// The key of what a tab's content shows that only a rebuild can follow.
uint32_t contentKey() {
    const auto& st = s_ui->st;
    uint32_t k = s_ui->tab;
    switch (s_ui->tab) {
        case kTabSeq:
            k = k * 131 + st.gen;
            k = k * 131 + st.current;
            k = k * 131 + (uint32_t)(st.queued + 1);
            k = k * 131 + st.chainPos + (st.chainOn ? 1000 : 0);
            k = k * 131 + (uint32_t)s_ui->seqSel;
            break;
        case kTabDrums:
            k = k * 131 + s_seq->bars;
            k = k * 131 + st.gen;
            k = k * 131 + (uint32_t)s_ui->drumFocus;
            break;
        case kTabSample:
            k = k * 131 + s_ui->view.rev;
            k = k * 131 + (uint32_t)s_ui->sliceSel;
            break;
        case kTabBass:
        case kTabPitch:
            k = k * 131 + (uint32_t)s_ui->meta.scale;
            k = k * 131 + noteRoot();
            k = k * 131 + s_seq->bars;
            k = k * 131 + (uint32_t)s_ui->noteFocus[noteIndex()];
            break;
        default: break;
    }
    return k;
}

void rebuildContent() {
    lv_obj_clean(w.content);
    w.nGrids = 0;
    w.hint = nullptr;
    for (auto& o : w.mixBar) o = nullptr;
    w.recSrc = w.recTime = w.recBar = nullptr;
    switch (s_ui->tab) {
        case kTabSeq: buildSeq(w.content); break;
        case kTabDrums: buildDrums(w.content); break;
        case kTabSample: buildSample(w.content); break;
        case kTabRec: buildRec(w.content); break;
        case kTabBass:
        case kTabPitch: buildNotes(w.content); break;
        case kTabMix: buildMix(w.content); break;
        default: break;
    }
    s_ui->contentKey = contentKey();
}

/* ── Actions ──────────────────────────────────────────────────────────── */

const char* actionLabel(int i) {
    switch (s_ui->tab) {
        case kTabSeq: {
            static const char* a[4] = {"NOWA", "KOPIUJ", "NAZWA", "ŁAŃCUCH"};
            return i == 1 && s_ui->copyArmed ? "KOPIUJ >" : a[i];
        }
        case kTabDrums: {
            if (i == 2) return kQuantName[(int)s_ui->st.quant];
            static const char* a[4] = {"UNDO", "CZYŚĆ PAD", "", "KIT"};
            return a[i];
        }
        case kTabRec: {
            static const char* a[4] = {"WEJŚCIE", "", "", "DO SLICERA"};
            return a[i];
        }
        case kTabSample: {
            if (i == 2) return kChopName[(int)s_ui->view.chopMode];
            static const char* a[4] = {"NAGRAJ", "PLIK", "", "UNDO"};
            return a[i];
        }
        case kTabBass:
        case kTabPitch: {
            static const char* a[4] = {"SKALA", "OKT -", "OKT +", "UNDO"};
            return a[i];
        }
        default: {
            if (i == 2) return s_ui->st.frozen[s_ui->mixSel] ? "ODMROŹ" : "ZAMROŹ";
            static const char* a[4] = {"ZAPISZ", "EKSPORT", "", "NOWY"};
            return a[i];
        }
    }
}

/// Moves with everything a save writes.
uint32_t saveKey() {
    const Ui& u = *s_ui;
    uint32_t k = 2166136261u;
    auto mix = [&k](uint32_t v) { k = (k ^ v) * 16777619u; };
    mix(u.st.edits);
    mix((uint32_t)u.view.kit);
    mix((uint32_t)u.view.bass);
    mix((uint32_t)u.view.pitch);
    mix(u.view.sampleFrames);
    for (char c : u.view.sampleName) mix((uint8_t)c);
    for (int i = 0; i < u.view.slices.count; ++i) mix(u.view.slices.start[i]);
    mix((uint32_t)u.meta.scale << 16 | (uint32_t)u.meta.root << 8 | u.meta.pitchOct);
    for (uint8_t l : u.meta.level) mix(l);
    return k;
}

/// A beat with nothing played into it is not kept.
bool beatHasNotes() {
    BeatEngine::SeqInfo info;
    for (int i = 0; i < kSeqs; ++i)
        if (s_engine->readSeqInfo(i, info) && info.events) return true;
    return false;
}

bool beatUnsaved() { return !s_ui->adoptAt && saveKey() != s_ui->savedKey && beatHasNotes(); }

void saveBeat(bool quiet) {
    s_ui->askedKey = saveKey();
    s_ui->saving = true;
    s_worker.save(s_ui->meta, quiet);
}

/// The next free name: BEAT 01, BEAT 02, ... An autosave never writes over
/// a beat that is already there.
void freshName() {
    for (int n = 1; n < 1000; ++n) {
        char name[16];
        std::snprintf(name, sizeof name, "BEAT %02d", n);
        bool taken = false;
        for (const auto& b : s_ui->view.beats) taken |= b.name == beatFolderName(name);
        if (taken) continue;
        s_ui->meta.name = name;
        return;
    }
}

void newBeat() {
    static BeatData* blank = nullptr;
    if (!blank) blank = new (std::nothrow) BeatData();
    if (!blank) return;
    *blank = BeatData{};
    blank->seqs[0].used = true;
    blank->bpm = s_ui->st.bpm;
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = blank;
    s_engine->pushCmd(c);
    freshName();
    s_worker.clearSample();
    s_ui->seqSel = 0;
    s_ui->adoptAt = nowMs() + 500;
    toast("nowy beat");
}

void runAfter() {
    Ui& u = *s_ui;
    const After a = u.after;
    u.after = After::None;
    if (a == After::NewBeat) newBeat();
    else if (a == After::Open) s_worker.openBeat(u.openNext);
    else if (a == After::Leave) {
        std::printf("[BeatFlow] back to the other firmware\n");
        // true: the main firmware may be marked rolled back by an image flashed over it before
        // (its own trial) -- the user asked to go back, so it is tried again.
        if (!crosspad_gui::fwViewService().flowSwitchAndRestart(true)) toast("nie ma drugiego firmware'u");
    }
}

/// @p a once the beat on screen is on the card. When the card refused this
/// very beat already, asking again goes on without it.
void saveThen(After a) {
    Ui& u = *s_ui;
    const bool refused = !u.saving && u.askedKey == saveKey();
    u.after = a;
    if (!beatUnsaved() || refused) runAfter();
    else saveBeat(true);
}

/// Every tick: a save that is over, and one that is due -- with the transport
/// stopped, so the card is never written while the loop plays.
void autosave() {
    Ui& u = *s_ui;
    const uint32_t now = nowMs(), key = saveKey();
    if (u.saving && u.view.saveRev != u.saveRev) {
        u.saving = false;
        if (u.view.saveOk) u.savedKey = u.askedKey;
        if (u.after != After::None) {
            if (u.view.saveOk) runAfter();
            else {
                u.after = After::None;
                toast("nie zapisano! ponów, by porzucić beat");
            }
        }
    }
    u.saveRev = u.view.saveRev;
    if (u.adoptAt) {
        if (!u.view.listsReady || !u.view.busy.empty() || (int32_t)(now - u.adoptAt) < 0) return;
        u.adoptAt = 0;
        u.savedKey = u.askedKey = key;
    }
    if (key != u.seenKey) {
        u.seenKey = key;
        u.seenAt = now;
    }
    if (u.saving || u.st.playing || u.recIn != RecIn::Off || !u.view.busy.empty()) return;
    if (now - u.seenAt < kAutosaveMs || key == u.savedKey || key == u.askedKey || !beatHasNotes()) return;
    saveBeat(true);
}

void tapAction(int i) {
    Ui& u = *s_ui;
    switch (u.tab) {
        case kTabSeq:
            if (i == 0) cmd(CmdType::NewSeq);
            else if (i == 1) {
                u.copyArmed = !u.copyArmed;
                s_padsToScreen.store(u.copyArmed);
                if (u.copyArmed) toast("KOPIUJ: wybierz pad 1-8 (miejsce)");
            } else if (i == 2) {
                Seq& s = *s_seq;
                int at = 0;
                for (int k = 0; k < (int)(sizeof kSeqNames / sizeof *kSeqNames); ++k)
                    if (!std::strcmp(s.name, kSeqNames[k])) at = k;
                cmd(CmdType::Rename, u.st.current, 0, 0, kSeqNames[(at + 1) % (sizeof kSeqNames / sizeof *kSeqNames)]);
            } else {
                if (!u.st.chainOn) {
                    ChainStep steps[kChainMax];
                    if (!s_engine->readChain(steps)) {
                        toast("łańcuch pusty: przytrzymaj gałkę na sekwencji");
                        break;
                    }
                }
                cmd(CmdType::Chain, 0, u.st.chainOn ? 0 : 1);
            }
            break;
        case kTabDrums:
            if (i == 0) cmd(CmdType::Undo);
            else if (i == 1) {
                cmd(CmdType::ClearPad, kDrums, (uint8_t)u.drumFocus);
                char b[40];
                std::snprintf(b, sizeof b, "skasowano pad %d %s", u.drumFocus + 1, kDrumLabel[u.drumFocus]);
                toast(b);
            } else if (i == 2) cmd(CmdType::SetQuant, (uint8_t)(((int)u.st.quant + 1) % 4));
            else openPicker(Picker::Kit);
            break;
        case kTabRec:
            if (i == 0) nextRecInput(1);
            else if (i == 3) setTab(kTabSample);
            break;
        case kTabSample:
            if (i == 0) setTab(kTabRec);
            else if (i == 1) openPicker(Picker::Sample);
            else if (i == 2) s_worker.rechop((ChopMode)(((int)u.view.chopMode + 1) % (int)ChopMode::Count));
            else cmd(CmdType::Undo);
            break;
        case kTabBass:
        case kTabPitch:
            if (i == 0) {
                u.meta.scale = (Scale)(((int)u.meta.scale + 1) % (int)Scale::Count);
                applyKey();
            } else if (i == 1 || i == 2) {
                // Each tab's own octave: 808's moves the key's root, PITCH stays where it sounds.
                const int d = i == 1 ? -1 : 1;
                if (u.tab == kTabPitch) {
                    u.meta.pitchOct = (uint8_t)std::clamp<int>(u.meta.pitchOct + d, 0, kPitchOctMax);
                } else {
                    const int root = u.meta.root + 12 * d;
                    if (root >= 24 && root <= 60) {
                        u.meta.root = (uint8_t)root;
                        u.meta.pitchOct = (uint8_t)std::clamp<int>(u.meta.pitchOct - d, 0, kPitchOctMax);
                    }
                }
                applyKey();
            } else {
                cmd(CmdType::Undo);
            }
            break;
        default:
            if (i == 0) saveBeat(false);
            else if (i == 1) s_worker.exportBeat(u.meta, u.st.current);
            else if (i == 2) {
                if (u.st.frozen[u.mixSel]) cmd(CmdType::Freeze, (uint8_t)u.mixSel);
                else s_worker.freeze((uint8_t)u.mixSel, u.st.current);
            } else {
                u.confirm = Confirm::NewBeat;
                openPicker(Picker::None);
            }
            break;
    }
}

void actionClicked(lv_event_t* e) { tapAction((int)(intptr_t)lv_event_get_user_data(e)); }

void tabClicked(lv_event_t* e) {
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    setTab(i < kTabButtons - 1 ? (Tab)i : s_ui->tab == kTabSeq ? kTabMix : kTabSeq);
}

void sourceClicked(lv_event_t*) {
    switch (s_ui->tab) {
        case kTabDrums: openPicker(Picker::Kit); break;
        case kTabSample: openPicker(Picker::Sample); break;
        case kTabRec: nextRecInput(1); break;
        case kTabBass: openPicker(Picker::Bass); break;
        case kTabPitch: openPicker(Picker::Pitch); break;
        default: openPicker(Picker::Beat); break;
    }
}

/* ── The overlay: a list to pick from, or a question ─────────────────── */

const std::vector<ListEntry>* pickList() {
    switch (s_ui->picker) {
        case Picker::Kit: return &s_ui->view.kits;
        case Picker::Bass: return &s_ui->view.basses;
        case Picker::Pitch: return &s_ui->view.pitches;
        case Picker::Sample: return &s_ui->view.samples;
        case Picker::Beat: return &s_ui->view.beats;
        default: return nullptr;
    }
}

/* ── USTAWIENIA: the device's quick settings (the drawer's rows) and Beat Flow's own ──
 * The drawer's fields and calls, so both firmwares keep one set of values:
 * Out 1 is codec 1, Out 2 codec 0 with the speakers on it, whose own is only
 * the STM's amp gate; pads and screen brightness. A value row is edited:
 * click, turn, click. */

enum SettingRow : int { kSetUsb, kSetOut1, kSetOut2, kSetSpeaker, kSetPads, kSetScreen, kSetMetronome, kSetSwing, kSetLeave,
                        kSettingRows };
constexpr uint8_t kSwingSteps[] = {0, 25, 50, 75};
bool s_settingEdit = false;

crosspad::CrosspadSettings& cfg() { return *crosspad::CrosspadSettings::getInstance(); }

void saveDeviceSettings() {
    if (crosspad::ISettingsUI* ui = crosspad::getSettingsUI()) ui->saveSettings();
}

bool usbAudioOn() { return crosspad::CrosspadSettings::getInstance() && cfg().usbAudioEnabled; }

std::string settingText(int i) {
    const auto& st = s_ui->st;
    char b[64];
    switch (i) {
        case kSetUsb:
            std::snprintf(b, sizeof b, "USB: %s", usbAudioOn() ? "MIDI + AUDIO (wejście USB)" : "SERIAL + MIDI (wgrywanie)");
            break;
        case kSetOut1: std::snprintf(b, sizeof b, "Out 1: %u%%", cfg().masterFX.outVolumeCodec[1][0]); break;
        case kSetOut2: std::snprintf(b, sizeof b, "Out 2 i głośniki: %u%%", cfg().masterFX.outVolumeCodec[0][0]); break;
        case kSetSpeaker: std::snprintf(b, sizeof b, "Głośniki: %s", cfg().masterFX.speakersEnabled ? "TAK" : "NIE"); break;
        case kSetPads: std::snprintf(b, sizeof b, "Jasność padów: %u%%", (unsigned)cfg().RGBbrightness * 100 / 255); break;
        case kSetScreen: std::snprintf(b, sizeof b, "Jasność ekranu: %u%%", cfg().LCDbrightness); break;
        case kSetMetronome: std::snprintf(b, sizeof b, "Metronom przy REC: %s", st.metronome ? "TAK" : "NIE"); break;
        case kSetSwing: std::snprintf(b, sizeof b, "Swing 1/16: %u%%", st.swing); break;
        default: std::snprintf(b, sizeof b, "Wyjdź do pełnego firmware'u"); break;
    }
    std::string t = b;
    if (s_settingEdit && i == s_ui->pickSel) t = "< " + t + " >";
    return t;
}

bool settingIsValue(int i) {
    return i == kSetOut1 || i == kSetOut2 || i == kSetPads || i == kSetScreen;
}

/// A value row turned by @p d detents while edited.
void settingTurn(int i, int d) {
    auto& c = cfg();
    auto& gp = crosspad_gui::getGuiPlatform();
    switch (i) {
        case kSetOut1:
            c.masterFX.outVolumeCodec[1][0] = (uint8_t)std::clamp(c.masterFX.outVolumeCodec[1][0] + 2 * d, 0, 100);
            gp.setHeadphoneVolume(c.masterFX.outVolumeCodec[1][0]);
            break;
        case kSetOut2:
            c.masterFX.outVolumeCodec[0][0] = (uint8_t)std::clamp(c.masterFX.outVolumeCodec[0][0] + 2 * d, 0, 100);
            gp.setSpeakerVolume(c.masterFX.outVolumeCodec[0][0]);
            break;
        case kSetPads:
            c.RGBbrightness = (uint8_t)std::clamp(c.RGBbrightness + 8 * d, 0, 255);
            crosspad::getPadLedController().setBrightness(c.RGBbrightness);
            break;
        case kSetScreen:
            c.LCDbrightness = (uint8_t)std::clamp(c.LCDbrightness + 5 * d, 5, 100);
            gp.setLcdBrightness(c.LCDbrightness);
            break;
        default: break;
    }
}

void settingChosen(int i) {
    const auto& st = s_ui->st;
    if (settingIsValue(i)) {
        s_settingEdit = !s_settingEdit;
        if (!s_settingEdit) saveDeviceSettings();   // NVS once the value is let go, as the drawer does
        return;
    }
    switch (i) {
        case kSetUsb: {
            const bool audio = !usbAudioOn();
            // Persisted and applied by the platform: the board re-enumerates in the other profile.
            crosspad_gui::getGuiPlatform().setUsbAudioEnabled(audio);
            toast(audio ? "USB: MIDI + AUDIO, płytka łączy się na nowo" : "USB: SERIAL + MIDI, płytka łączy się na nowo");
            break;
        }
        case kSetSpeaker: {
            auto& c = cfg();
            c.masterFX.speakersEnabled = !c.masterFX.speakersEnabled;
            c.stm.audioEn = c.masterFX.speakersEnabled ? 1 : 0;
            if (c.masterFX.speakersEnabled) crosspad_gui::getGuiPlatform().setSpeakerVolume(c.masterFX.outVolumeCodec[0][0]);
            else crosspad_gui::getGuiPlatform().writeStmConfig8(REG_CTL_AUDIO_EN, 0);   // the amp off at once
            saveDeviceSettings();
            break;
        }
        case kSetMetronome: cmd(CmdType::Metronome, 0, st.metronome ? 0 : 1); break;
        case kSetSwing: {
            int at = 0;
            for (int k = 0; k < 4; ++k)
                if (kSwingSteps[k] <= st.swing) at = k;
            cmd(CmdType::SetSwing, kSwingSteps[(at + 1) % 4]);
            break;
        }
        default:
            closeOverlay();
            s_ui->confirm = Confirm::Leave;
            openPicker(Picker::None);
            break;
    }
}

void paintOverlay() {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) {
        setText(w.ovTitle, u.confirm == Confirm::NewBeat ? "NOWY BEAT?" : "WYJŚĆ Z BEAT FLOW?");
        const char* lines[7] = {"", u.confirm == Confirm::NewBeat ? "Obecny beat zostaje na karcie." : "Wrócisz do pełnego firmware'u",
                                u.confirm == Confirm::NewBeat ? "Sekwencje A-H i SLICER od nowa." : "w drugim slocie (A/B).",
                                "", "klik gałki = TAK", "power = NIE", ""};
        for (int i = 0; i < 7; ++i) {
            setText(w.ovRows[i], lines[i]);
            lv_obj_set_style_bg_opa(w.ovRows[i], LV_OPA_TRANSP, 0);
        }
        setText(w.ovHint, "");
        return;
    }
    const auto* list = pickList();
    static const char* titles[] = {"", "KIT", "808 I BASY", "PITCH PLAY", "SLICER: KITY I NAGRANIA", "BEATY", "USTAWIENIA"};
    setText(w.ovTitle, titles[(int)u.picker]);
    const bool settings = u.picker == Picker::Settings;
    const int n = settings ? kSettingRows : list ? (int)list->size() + (u.picker == Picker::Beat ? 1 : 0) : 0;
    const int first = std::clamp(u.pickSel - 3, 0, std::max(0, n - 7));
    for (int r = 0; r < 7; ++r) {
        const int i = first + r;
        std::string text;
        if (i < n) {
            if (settings) text = settingText(i);
            else if (u.picker == Picker::Beat) text = i == 0 ? "+ NOWY BEAT" : (*list)[(size_t)i - 1].name;
            else text = (*list)[(size_t)i].name;
        }
        setText(w.ovRows[r], text.c_str());
        lv_obj_set_user_data(w.ovRows[r], (void*)(intptr_t)i);
        const bool sel = i == u.pickSel && i < n;
        lv_obj_set_style_bg_opa(w.ovRows[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(w.ovRows[r], lv_color_hex(sel ? C_DARK : C_TEXT), 0);
    }
    setText(w.ovHint, settings ? (s_settingEdit ? "kręć: wartość · klik: gotowe" : "gałka: wybór · klik: zmień · power: zamknij")
                      : n ? "gałka: wybór · klik: wczytaj · power: zamknij" : "nic tu nie ma na karcie");
}

void openPicker(Picker p) {
    Ui& u = *s_ui;
    u.picker = p;
    u.pickSel = 0;
    if (p == Picker::Kit) u.pickSel = std::max(0, u.view.kit);
    if (p == Picker::Bass) u.pickSel = std::max(0, u.view.bass);
    if (p == Picker::Pitch) u.pickSel = std::max(0, u.view.pitch);
    lv_obj_set_style_border_color(w.overlay, lv_color_hex(kTabAccent[u.tab]), 0);
    lv_obj_set_style_bg_color(w.ovRows[0], lv_color_hex(kTabAccent[u.tab]), 0);
    for (auto* r : w.ovRows) lv_obj_set_style_bg_color(r, lv_color_hex(kTabAccent[u.tab]), 0);
    paintOverlay();
    show(w.overlay, true);
    lv_obj_move_foreground(w.overlay);
}

void closeOverlay() {
    if (s_settingEdit) {
        s_settingEdit = false;
        saveDeviceSettings();
    }
    s_ui->picker = Picker::None;
    s_ui->confirm = Confirm::None;
    show(w.overlay, false);
}

void pickChosen(int i) {
    Ui& u = *s_ui;
    if (u.picker == Picker::Settings) {
        if (i >= 0 && i < kSettingRows) settingChosen(i);
        if (u.picker == Picker::Settings) paintOverlay();   // stays open; the engine's answer shows next tick
        return;
    }
    const auto* list = pickList();
    if (!list) return;
    switch (u.picker) {
        case Picker::Kit:
            if (i < (int)list->size()) s_worker.loadKit(i);
            break;
        case Picker::Bass:
            if (i < (int)list->size()) s_worker.loadInstrument(kBass, i);
            break;
        case Picker::Pitch:
            if (i < (int)list->size()) s_worker.loadInstrument(kPitch, i);
            break;
        case Picker::Sample:
            if (i < (int)list->size()) s_worker.loadSample((*list)[(size_t)i].path);
            break;
        case Picker::Beat:
            if (i == 0) {
                closeOverlay();
                u.confirm = Confirm::NewBeat;
                openPicker(Picker::None);
                return;
            }
            if (i - 1 < (int)list->size()) {
                u.openNext = (*list)[(size_t)i - 1].path;
                saveThen(After::Open);
            }
            break;
        default: break;
    }
    closeOverlay();
}

void rowClicked(lv_event_t* e) {
    lv_obj_t* r = lv_event_get_target_obj(e);
    if (s_ui->confirm != Confirm::None) return;
    pickChosen((int)(intptr_t)lv_obj_get_user_data(r));
}

void confirmYes() {
    const Confirm c = s_ui->confirm;
    closeOverlay();
    if (c == Confirm::NewBeat) saveThen(After::NewBeat);
    else if (c == Confirm::Leave) saveThen(After::Leave);
}

/* ── Input ────────────────────────────────────────────────────────────── */

void encoderTurn(int d) {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) return;
    if (u.picker == Picker::Settings && s_settingEdit) {
        settingTurn(u.pickSel, d);
        paintOverlay();
        return;
    }
    if (u.picker != Picker::None) {
        const auto* list = pickList();
        const int n = u.picker == Picker::Settings ? kSettingRows
                      : list ? (int)list->size() + (u.picker == Picker::Beat ? 1 : 0) : 0;
        if (n) u.pickSel = std::clamp(u.pickSel + d, 0, n - 1);
        paintOverlay();
        return;
    }
    switch (u.tab) {
        case kTabSeq:
            u.seqSel = std::clamp(u.seqSel + d, 0, kSeqs - 1);
            if (!u.st.playing) cmd(CmdType::Select, (uint8_t)u.seqSel);
            break;
        case kTabDrums:
            if (u.alt) {
                cmd(CmdType::SetBpm, 0, 0, std::clamp(std::round(u.st.bpm) + d, 40.0f, 240.0f));
            } else {
                u.drumFocus = (u.drumFocus + d + 16) % 16;
            }
            break;
        case kTabSample:
            if (u.alt) {
                const int32_t step = std::max<int32_t>(64, (int32_t)(u.view.sampleFrames / 1000));
                s_worker.moveCut(u.sliceSel, d * step);
            } else {
                const int n = std::max<int>(1, u.view.slices.count);
                u.sliceSel = (u.sliceSel + d + n) % n;
            }
            break;
        case kTabRec: nextRecInput(d); break;
        case kTabBass:
        case kTabPitch: {
            if (u.alt) {
                u.meta.root = (uint8_t)std::clamp<int>(u.meta.root + d, 24, 60);
                applyKey();
            } else {
                int& f = u.noteFocus[noteIndex()];
                f = (f + d + 16) % 16;
            }
            break;
        }
        default:
            u.meta.level[u.mixSel] = (uint8_t)std::clamp<int>(u.meta.level[u.mixSel] + 2 * d, 0, 100);
            applyLevels();
            break;
    }
}

void recInClick() {
    Ui& u = *s_ui;
    crosspad::ISampleTools* t = tools();
    if (!t) return;
    if (u.recIn == RecIn::Off) {
        if (u.recSrc == crosspad::RecInput::Usb && !t->inputAvailable(crosspad::RecInput::Usb)) {
            toast("USB: włącz MIDI + AUDIO w ustawieniach");
            return;
        }
        if (!t->startRecording()) {
            toast("nie mogę nagrywać z tego wejścia");
            return;
        }
        u.recIn = RecIn::Recording;
        u.recStart = nowMs();
    } else if (u.recIn == RecIn::Recording) {
        t->stopRecording();
        u.recIn = RecIn::Waiting;
    }
}

void encoderClick() {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) { confirmYes(); return; }
    if (u.picker != Picker::None) { pickChosen(u.pickSel); return; }
    if (u.alt) { u.alt = false; return; }
    if (u.tab == kTabRec) { recInClick(); return; }
    if (u.tab == kTabSeq || u.tab == kTabMix) {
        cmd(u.st.playing ? CmdType::Stop : CmdType::Play);
        return;
    }
    cmd(CmdType::Record, (uint8_t)trackOf(u.tab));   // again on the same track: recording ends, the loop plays on
}

void encoderHold() {
    Ui& u = *s_ui;
    if (u.picker != Picker::None || u.confirm != Confirm::None) return;
    switch (u.tab) {
        case kTabSeq: {
            BeatEngine::SeqInfo tmp;
            s_engine->readSeqInfo(u.seqSel, tmp);
            if (!tmp.used) { toast("ta sekwencja jest pusta"); break; }
            cmd(CmdType::ChainAdd, (uint8_t)u.seqSel, 1);
            char b[32];
            std::snprintf(b, sizeof b, "łańcuch + %c", 'A' + u.seqSel);
            toast(b);
            break;
        }
        case kTabRec: break;
        case kTabMix:
            u.mixSel = (u.mixSel + 1) % kTracks;
            break;
        default:
            u.alt = !u.alt;
            if (u.alt) toast(u.tab == kTabDrums ? "BPM: kręć gałką" : u.tab == kTabSample ? "przesuń cięcie gałką" : "tonacja: kręć gałką");
            break;
    }
}

void onEncoderKey(lv_event_t* e) {
    const uint32_t k = lv_event_get_key(e);
    if (k != LV_KEY_LEFT && k != LV_KEY_RIGHT && k != LV_KEY_ENTER) return;
    lv_event_stop_processing(e);
    if (k == LV_KEY_ENTER) {
        if (s_ui->swallowEnter) s_ui->swallowEnter = false;
        else encoderClick();
        return;
    }
    encoderTurn(k == LV_KEY_LEFT ? -1 : 1);
}

void onEncoderLong(lv_event_t*) {
    s_ui->swallowEnter = true;   // LVGL sends the click too when the group holds one object
    encoderHold();
}

/* Power: the overlay, a mode, a recording, the transport -- one step back
 * each; with nothing left, the question of going back to the full firmware. */
bool onPowerBack(void*) {
    Ui& u = *s_ui;
    if (u.picker != Picker::None || u.confirm != Confirm::None) closeOverlay();
    else if (u.alt) u.alt = false;
    else if (u.copyArmed) {
        u.copyArmed = false;
        s_padsToScreen.store(false);
    } else if (u.recIn == RecIn::Recording) recInClick();
    else if (u.st.playing) cmd(CmdType::Stop);
    else {
        u.confirm = Confirm::Leave;
        openPicker(Picker::None);
    }
    return true;
}

/// A pad, on the screen's side: what the tab does with it beside playing.
void padOnScreen(uint8_t pad, uint8_t vel) {
    Ui& u = *s_ui;
    if (!vel) return;
    u.flashAt[pad] = nowMs();
    switch (u.tab) {
        case kTabDrums: u.drumFocus = pad; break;
        case kTabBass:
        case kTabPitch: u.noteFocus[noteIndex()] = pad; break;
        case kTabSeq:
            if (pad < 8) {
                if (u.copyArmed) {
                    if (pad != u.st.current) cmd(CmdType::CopySeq, u.st.current, pad);
                    u.copyArmed = false;
                    s_padsToScreen.store(false);
                    char b[32];
                    std::snprintf(b, sizeof b, "skopiowano %c > %c", 'A' + u.st.current, 'A' + pad);
                    toast(b);
                    break;
                }
                BeatEngine::SeqInfo tmp;
                s_engine->readSeqInfo(pad, tmp);
                if (!tmp.used) { toast("pusta sekwencja: NOWA albo KOPIUJ"); break; }
                u.seqSel = pad;
                cmd(u.st.playing ? CmdType::Queue : CmdType::Select, pad);
            } else if (pad >= 8 && pad < 8 + kTracks) {
                cmd(CmdType::Mute, (uint8_t)(pad - 8), u.st.mute[pad - 8] ? 0 : 1);
            } else if (pad == 12) {
                cmd(CmdType::NewSeq);
            } else if (pad == 13) {
                const uint8_t next = u.st.bars == 1 ? 2 : u.st.bars == 2 ? 4 : 1;
                cmd(CmdType::SetBars, u.st.current, next);
            } else if (pad == 14) {
                cmd(CmdType::ChainClear);
                toast("łańcuch wyczyszczony");
            } else if (pad == 15) {
                tapAction(3);
            }
            break;
        case kTabSample:
            if (pad < std::max<int>(1, u.view.slices.count)) u.sliceSel = pad;
            break;
        case kTabMix:
            if (pad < kTracks) cmd(CmdType::Mute, pad, u.st.mute[pad] ? 0 : 1);
            else if (pad >= 4 && pad < 4 + kTracks) cmd(CmdType::Solo, (uint8_t)(pad - 4), u.st.solo[pad - 4] ? 0 : 1);
            else if (pad == 15) openPicker(Picker::Settings);
            break;
        default: break;
    }
}

/* ── LEDs ─────────────────────────────────────────────────────────────── */

void drawLeds() {
    Ui& u = *s_ui;
    const uint32_t now = nowMs();
    const bool blink = (now / 250) & 1;
    uint32_t want[16] = {};
    const uint16_t seqHits[2] = {s_player->takeHits(kDrums), s_player->takeHits(kSample)};
    static uint32_t hitAt[2][16];
    for (int t = 0; t < 2; ++t)
        for (int p = 0; p < 16; ++p)
            if (seqHits[t] & (1u << p)) hitAt[t][p] = now;
    switch (u.tab) {
        case kTabSeq: {
            BeatEngine::SeqInfo tmp;
            for (uint8_t p = 0; p < 8; ++p) {
                s_engine->readSeqInfo(p, tmp);
                if (p == u.st.current) want[p] = C_SEQ;
                else if ((int)p == u.st.queued) want[p] = blink ? C_SEQ : dim(C_SEQ, 6);
                else if (tmp.used) want[p] = dim(C_SEQ, 6);
            }
            for (uint8_t t = 0; t < kTracks; ++t) want[8 + t] = u.st.mute[t] ? 0x500000 : dim(kTrackColor[t], 2);
            want[12] = 0x404040;
            want[13] = dim(C_SEQ, 3);
            want[14] = 0x300000;
            want[15] = u.st.chainOn ? C_SEQ : dim(C_SEQ, 5);
            break;
        }
        case kTabDrums:
            for (int p = 0; p < 16; ++p) want[p] = now - hitAt[0][p] < kFlashMs ? kDrumColor[p] : dim(kDrumColor[p], 4);
            if (!blink) want[u.drumFocus] = kDrumColor[u.drumFocus];
            break;
        case kTabRec:
        case kTabSample: {
            const int n = u.view.hasSample ? u.view.slices.count : 0;
            for (int p = 0; p < n; ++p)
                want[p] = now - hitAt[1][p] < kFlashMs || p == u.sliceSel ? C_SAMPLE : dim(C_SAMPLE, 5);
            break;
        }
        case kTabBass:
        case kTabPitch: {
            const uint32_t c = kTrackColor[noteTrack()];
            for (uint8_t p = 0; p < 16; ++p) want[p] = scaleIsRoot(u.meta.scale, p) ? c : dim(c, 4);
            want[u.noteFocus[noteIndex()]] = blink ? 0xFFFFFF : c;
            break;
        }
        default:
            for (uint8_t t = 0; t < kTracks; ++t) {
                want[t] = u.st.mute[t] ? 0x500000 : kTrackColor[t];
                want[4 + t] = u.st.solo[t] ? kTrackColor[t] : dim(kTrackColor[t], 6);
            }
            want[15] = 0x303030;   // USTAWIENIA
            break;
    }
    if (u.copyArmed) {
        for (auto& c : want) c = blink ? c : 0x300000;
    }
    for (int p = 0; p < 16; ++p)
        if (now - u.flashAt[p] < kFlashMs) want[p] = 0xFFFFFF;
    crosspad::PadManager& pm = crosspad::getPadManager();
    for (uint8_t i = 0; i < 16; ++i) {
        if (!u.ledsStale && want[i] == u.leds[i]) continue;
        u.leds[i] = want[i];
        pm.setPadColor(i, crosspad::RgbColor((want[i] >> 16) & 0xFF, (want[i] >> 8) & 0xFF, want[i] & 0xFF));
    }
    u.ledsStale = false;
}

/* ── The bars ─────────────────────────────────────────────────────────── */

void paintTop() {
    Ui& u = *s_ui;
    const auto& st = u.st;
    const bool rec = st.rec >= 0;
    bg(w.recBadge, rec ? C_REC : st.playing ? 0x2E7D32 : 0x2A2D32);
    setText(w.recLbl, rec ? "REC" : st.playing ? "PLAY" : "STOP");
    char b[48];
    std::snprintf(b, sizeof b, "%.0f BPM", (double)st.bpm);
    setText(w.bpm, b);
    lv_obj_set_style_bg_opa(w.bpm, u.alt && u.tab == kTabDrums ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    const int bar = st.tick / kTicksBar;
    for (int i = 0; i < 4; ++i) {
        show(w.dot[i], i < st.bars);
        lv_obj_set_style_bg_color(w.dot[i], lv_color_hex(kTabAccent[u.tab]), 0);
        lv_obj_set_style_bg_opa(w.dot[i], st.playing && i == bar ? LV_OPA_COVER : LV_OPA_30, 0);
    }
    std::snprintf(b, sizeof b, "SEKW %c / %uT", 'A' + st.current, st.bars);
    setText(w.seqLbl, b);
    std::snprintf(b, sizeof b, "GŁOSY %u/%d", s_player->voices(), RamSampler::kVoices);
    setText(w.voices, b);
}

void paintSource() {
    Ui& u = *s_ui;
    const Worker::View& v = u.view;
    std::string name, info;
    char b[96];
    const bool dirty = !u.adoptAt && saveKey() != u.savedKey;
    switch (u.tab) {
        case kTabSeq:
        case kTabMix: {
            name = u.meta.name + (dirty ? " *" : "");
            int used = 0;
            BeatEngine::SeqInfo tmp;
            for (int i = 0; i < kSeqs; ++i) {
                s_engine->readSeqInfo(i, tmp);
                used += tmp.used;
            }
            if (u.tab == kTabSeq) std::snprintf(b, sizeof b, "sekwencje: %d | %s", used, u.st.chainOn ? "łańcuch gra" : "pętla");
            else std::snprintf(b, sizeof b, "4 ścieżki | takty: %u | PSRAM %u kB", u.st.bars, (unsigned)(v.psramFree / 1024));
            info = b;
            break;
        }
        case kTabDrums: {
            name = v.kit >= 0 && v.kit < (int)v.kits.size() ? v.kits[(size_t)v.kit].name : (v.listsReady ? "brak kitu" : "...");
            int hits = 0;
            const EventList& d = s_seq->tracks[kDrums];
            for (uint16_t i = 0; i < d.count; ++i) hits += d.ev[i].id == u.drumFocus;
            std::snprintf(b, sizeof b, "pad %d %s: %d uderzeń | %s", u.drumFocus + 1, kDrumLabel[u.drumFocus], hits,
                          kQuantName[(int)u.st.quant]);
            info = b;
            break;
        }
        case kTabRec:
            name = "RECORDER";
            info = "nagranie trafia pocięte do SLICERA";
            break;
        case kTabSample:
            name = v.hasSample ? v.sampleName : "brak sampla";
            if (v.hasSample)
                std::snprintf(b, sizeof b, "%.1f s | %u slice | RAM", (double)v.sampleSeconds, v.slices.count);
            else
                std::snprintf(b, sizeof b, "NAGRAJ albo PLIK");
            info = b;
            break;
        case kTabBass:
        case kTabPitch: {
            const auto& list = u.tab == kTabPitch ? v.pitches : v.basses;
            const int at = u.tab == kTabPitch ? v.pitch : v.bass, f = u.noteFocus[noteIndex()];
            name = at >= 0 && at < (int)list.size() ? list[(size_t)at].name : "...";
            std::snprintf(b, sizeof b, "%s %s | pad %d = %s%s", kNoteName[u.meta.root % 12], kScaleName[(int)u.meta.scale],
                          f + 1, noteName(noteForPad(noteTrack(), (uint8_t)f)).c_str(), u.alt ? " | tonacja" : "");
            info = b;
            break;
        }
        default: break;
    }
    setText(w.srcName, name.c_str());
    setText(w.srcInfo, info.c_str());
}

void paintContent() {
    Ui& u = *s_ui;
    if (contentKey() != u.contentKey) rebuildContent();
    for (int i = 0; i < w.nGrids; ++i) lv_obj_invalidate(w.grid[i]);
    if (u.tab == kTabMix && w.mixBar[0]) {
        for (uint8_t t = 0; t < kTracks; ++t) {
            lv_bar_set_value(w.mixBar[t], u.meta.level[t], LV_ANIM_OFF);
            char b[24];
            const float lvl = u.meta.level[t] / 100.0f;
            if (lvl <= 0.001f) std::snprintf(b, sizeof b, "--");
            else std::snprintf(b, sizeof b, "%.0f", 20.0 * std::log10((double)lvl));
            setText(w.mixDb[t], b);
            bg(w.mixM[t], u.st.mute[t] ? 0x8A1F1A : 0x1B1D21);
            bg(w.mixS[t], u.st.solo[t] ? kTrackColor[t] : 0x1B1D21);
            bg(w.mixZ[t], u.st.frozenLive[t] ? 0x2F7FD0 : u.st.frozen[t] ? 0x1D3550 : 0x1B1D21);
            lv_obj_set_style_bg_color(w.mixRow[t], lv_color_hex(0x1A1D22), 0);
            lv_obj_set_style_bg_opa(w.mixRow[t], (int)t == u.mixSel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
    }
    if (u.tab == kTabRec && w.recBar) {
        const bool on = u.recIn == RecIn::Recording;
        setText(w.recSrc, recSrcName(u.recSrc));
        lv_bar_set_value(w.recBar, (int32_t)(u.peak * 100.0f), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(w.recBar, lv_color_hex(u.peak > 0.95f ? C_REC : on ? C_SAMPLE : C_FX), LV_PART_INDICATOR);
        char b[48];
        if (on) std::snprintf(b, sizeof b, "NAGRYWA %.1f / %u s", (double)(nowMs() - u.recStart) / 1000.0, (unsigned)(kMaxRecMs / 1000));
        else std::snprintf(b, sizeof b, "%s", u.recIn == RecIn::Waiting ? "zapisuję nagranie..." : "GOTOWY");
        setText(w.recTime, b);
        lv_obj_set_style_text_color(w.recTime, lv_color_hex(on ? C_REC : C_TEXT), 0);
        setText(w.hint, on ? "klik gałki: stop" : "klik gałki: nagrywaj · obrót: wejście · pady: ostatnie nagranie");
    }
    if (w.hint && u.tab != kTabRec) {
        char b[96] = "";
        if (u.tab == kTabDrums)
            std::snprintf(b, sizeof b, u.alt ? "BPM: kręć gałką · klik/power: koniec" : "gałka: pad · klik: REC · przytrzymaj: BPM · power: STOP");
        else if (u.tab == kTabSample)
            std::snprintf(b, sizeof b, u.alt ? "slice %d: kręć = przesuń cięcie · klik: koniec" : "slice %d/%d · gałka: wybór · przytrzymaj: przesuń",
                          u.sliceSel + 1, std::max<int>(1, u.view.slices.count));
        else if (u.tab == kTabMix)
            std::snprintf(b, sizeof b, "MIX jeszcze raz: SEKW · przytrzymaj gałkę: ścieżka");
        if (u.tab != kTabSeq) setText(w.hint, b);
    }
    for (int i = 0; i < 4; ++i) {
        const char* t = actionLabel(i);
        setText(w.actLbl[i], t);
        show(w.actBtn[i], t[0] != 0);
        // A long label (CZYŚĆ PAD, CHOP AUTO) in the small font: a quarter of the row is ~70 px.
        const lv_font_t* f = lv_text_get_width(t, std::strlen(t), &lv_font_montserrat_14, 0) > 66 ? &lv_font_montserrat_10
                                                                                                   : &lv_font_montserrat_14;
        if (lv_obj_get_style_text_font(w.actLbl[i], 0) != f) lv_obj_set_style_text_font(w.actLbl[i], f, 0);
    }
    if (u.tab == kTabSeq) bg(w.actBtn[1], u.copyArmed ? 0x1D3A48 : C_BTN);
}

void setTab(Tab t) {
    Ui& u = *s_ui;
    if (t >= kTabCount) return;
    if (u.recIn != RecIn::Off && t != kTabRec) {
        toast("najpierw zatrzymaj nagranie: klik gałki");
        return;
    }
    // The input is held only while REC is on screen.
    const bool enterRec = t == kTabRec && u.tab != kTabRec;
    if (u.tab == kTabRec && t != kTabRec && tools()) tools()->releaseInput();
    u.tab = t;
    s_tabNow.store(t);
    u.alt = false;
    if (u.copyArmed) {
        u.copyArmed = false;
        s_padsToScreen.store(false);
    }
    const uint32_t acc = kTabAccent[t];
    lv_obj_set_style_text_color(w.srcName, lv_color_hex(acc), 0);
    lv_obj_set_style_bg_color(w.bpm, lv_color_hex(acc), 0);
    for (int i = 0; i < kTabButtons; ++i) {
        const bool on = i == buttonOf(t);
        bg(w.tabBtn[i], on ? acc : C_BTN);
        lv_obj_set_style_border_color(w.tabBtn[i], lv_color_hex(on ? acc : C_BTN_BD), 0);
        lv_obj_set_style_text_color(w.tabLbl[i], lv_color_hex(on ? C_DARK : 0xD6D8DC), 0);
    }
    setText(w.tabLbl[kTabButtons - 1], t == kTabSeq ? "SEKW" : t == kTabMix ? "MIX" : "BEAT");
    for (auto* b : w.actBtn) bg(b, C_BTN);
    u.ledsStale = true;
    rebuildContent();
    paintSource();
    paintContent();
    if (enterRec) {
        u.peak = 0;
        selectRecInput();
    }
}

/* ── The tick ─────────────────────────────────────────────────────────── */

void tick(lv_timer_t*) {
    static uint32_t frozenRevSeen = 0;
    Ui& u = *s_ui;
    if (s_group && !lv_group_get_editing(s_group)) lv_group_set_editing(s_group, true);
    const uint32_t now = nowMs();

    // Pads.
    PadEv evs[kPadRing];
    int n = 0;
    xSemaphoreTake(s_padLock, portMAX_DELAY);
    while (s_padTail != s_padHead) {
        evs[n++] = s_padRing[s_padTail];
        s_padTail = (s_padTail + 1) % kPadRing;
    }
    xSemaphoreGive(s_padLock);
    for (int i = 0; i < n; ++i) padOnScreen(evs[i].pad, evs[i].vel);

    // The worker.
    const uint32_t openedBefore = u.view.openedRev, msgBefore = u.view.messageRev;
    const bool listsBefore = u.view.listsReady;
    if (s_worker.view(u.view.rev, u.view)) {
        if (u.view.openedRev != openedBefore && u.view.opened) {
            Cmd c;
            c.type = CmdType::Load;
            c.ptr = u.view.opened;   // the worker keeps it until the next beat is opened
            s_engine->pushCmd(c);
            u.meta = u.view.openedMeta;
            applyKey();
            applyLevels();
            u.seqSel = 0;
            u.sliceSel = 0;
            u.adoptAt = now + 500;
        }
        // The first lists: a name no beat has, until a beat is opened over it.
        if (!listsBefore && u.view.listsReady && !u.view.openedRev) freshName();
        if (u.view.messageRev != msgBefore && !u.view.message.empty()) toast(u.view.message.c_str());
        if (u.view.busy.empty() && w.toast && u.toastUntil == 0) show(w.toast, false);
    }
    if (!u.view.busy.empty()) {
        char b[64];
        if (u.view.progress) std::snprintf(b, sizeof b, "%s... %u%%", u.view.busy.c_str(), u.view.progress);
        else std::snprintf(b, sizeof b, "%s...", u.view.busy.c_str());
        setText(w.toast, b);
        show(w.toast, true);
        u.toastUntil = now + 400;
    }
    if (u.toastUntil && (int32_t)(now - u.toastUntil) >= 0) {
        u.toastUntil = 0;
        show(w.toast, false);
    }


    // REC.
    if (crosspad::ISampleTools* t = tools()) {
        if (u.tab == kTabRec) {
            float l = 0, r = 0;
            t->peaks(l, r);
            u.peak = std::max({l, r, u.peak * 0.85f});
        }
        if (u.recIn == RecIn::Recording && now - u.recStart > kMaxRecMs) recInClick();
        if (u.recIn == RecIn::Waiting) {
            const crosspad::RecStatus rs = t->recStatus();
            if (!rs.recording) {
                if (!rs.error.empty()) toast(("nagranie: " + rs.error).c_str());
                u.recIn = RecIn::Off;
                if (rs.error.empty() && !rs.file.empty()) {
                    s_worker.loadSample(rs.file);
                    u.sliceSel = 0;
                    setTab(kTabSample);   // straight to its cuts, on the pads
                }
            }
        }
    }

    // The engine.
    u.st = s_engine->status();
    if (u.st.gen != u.seqGen || u.st.current != u.seqCur) {
        s_engine->readSeq(u.st.current, *s_seq);
        u.seqGen = u.st.gen;
        u.seqCur = u.st.current;
    }
    u.step = (uint16_t)(u.st.tick / (kPpq / 4));
    autosave();

    // Freezes: a new one to the engine; one it let go of back to the worker.
    if (u.view.frozenRev != frozenRevSeen && u.view.frozen) {
        frozenRevSeen = u.view.frozenRev;
        const FrozenAudio* f = u.view.frozen;
        const uint8_t t = f->track;
        if (u.frozenRetired[t]) s_worker.releaseFrozen(u.frozenRetired[t]);
        u.frozenRetired[t] = u.frozenHeld[t];
        u.frozenHeld[t] = f;
        u.frozenSeen[t] = false;
        Cmd c;
        c.type = CmdType::Freeze;
        c.a = t;
        c.ptr = f;
        s_engine->pushCmd(c);
    }
    for (uint8_t t = 0; t < kTracks; ++t) {
        if (u.frozenHeld[t] && u.st.frozen[t] == u.frozenHeld[t]) u.frozenSeen[t] = true;
        if (u.frozenRetired[t] && u.st.frozen[t] != u.frozenRetired[t] && u.frozenSeen[t]) {
            s_worker.releaseFrozen(u.frozenRetired[t]);
            u.frozenRetired[t] = nullptr;
        }
        if (u.frozenHeld[t] && u.frozenSeen[t] && u.st.frozen[t] != u.frozenHeld[t]) {
            s_worker.releaseFrozen(u.frozenHeld[t]);   // thawed: an edit, a load, ODMROŹ
            u.frozenHeld[t] = nullptr;
            u.frozenSeen[t] = false;
        }
    }

    paintTop();
    paintSource();
    paintContent();
    if (u.picker == Picker::Settings) paintOverlay();
    drawLeds();
}

/* ── Build and teardown ───────────────────────────────────────────────── */

lv_obj_t* button(lv_obj_t* parent, const char* text, lv_obj_t** lbl, const lv_font_t* font) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_height(b, LV_PCT(100));
    lv_obj_set_width(b, 1);
    lv_obj_set_flex_grow(b, 1);
    bg(b, C_BTN);
    lv_obj_set_style_radius(b, 5, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(C_BTN_BD), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x24272C), LV_STATE_PRESSED);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_t* l = label(b, text, font, C_TEXT);
    lv_obj_center(l);
    if (lbl) *lbl = l;
    return b;
}

void buildOverlay() {
    w.overlay = box(w.root);
    lv_obj_add_flag(w.overlay, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(w.overlay, 296, 200);
    lv_obj_center(w.overlay);
    bg(w.overlay, 0x101318);
    lv_obj_set_style_border_width(w.overlay, 2, 0);
    lv_obj_set_style_radius(w.overlay, 6, 0);
    lv_obj_set_style_pad_all(w.overlay, 6, 0);
    lv_obj_set_flex_flow(w.overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(w.overlay, 2, 0);
    w.ovTitle = label(w.overlay, "", &lv_font_montserrat_16, C_TEXT);
    for (auto*& r : w.ovRows) {
        r = label(w.overlay, "", &lv_font_montserrat_14, C_TEXT);
        lv_obj_set_width(r, 280);
        lv_label_set_long_mode(r, LV_LABEL_LONG_DOT);
        lv_obj_set_style_pad_hor(r, 4, 0);
        lv_obj_set_style_radius(r, 3, 0);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(r, rowClicked, LV_EVENT_CLICKED, nullptr);
    }
    w.ovHint = label(w.overlay, "", &lv_font_montserrat_10, C_MUTED);
    show(w.overlay, false);
}

lv_obj_t* lv_CreateBeatFlow(lv_obj_t* parent, App*) {
    if (!s_padLock) s_padLock = xSemaphoreCreateMutex();
    if (!s_ui) s_ui = new Ui();
    if (!s_seq) s_seq = new Seq();
    if (!s_engine) {
        s_engine = new BeatEngine();
        s_player = new BeatPlayer(*s_engine);
        s_node = new BeatNode();
        crosspad::getAudioModule().addNode(s_node);
        s_worker.start(*s_player);
    }
    Ui& u = *s_ui;
    u.meta.name = u.meta.name.empty() ? "BEAT 01" : u.meta.name;
    applyKey();
    applyLevels();
    s_engine->readSeq(0, *s_seq);

    w = Widgets{};
    w.root = box(parent);
    lv_obj_set_size(w.root, lv_pct(100), lv_pct(100));
    bg(w.root, C_BG);
    lv_obj_set_flex_flow(w.root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(w.root, 4, 0);
    lv_obj_set_style_pad_bottom(w.root, 6, 0);

    // Top bar.
    lv_obj_t* top = box(w.root);
    lv_obj_set_size(top, lv_pct(100), 26);
    bg(top, C_BAR);
    lv_obj_set_style_border_width(top, 1, 0);
    lv_obj_set_style_border_side(top, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(top, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_pad_hor(top, 8, 0);
    row(top, 7, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(top, LV_OBJ_FLAG_CLICKABLE);   // a tap: USTAWIENIA
    lv_obj_add_event_cb(top, [](lv_event_t*) { openPicker(Picker::Settings); }, LV_EVENT_CLICKED, nullptr);
    w.recBadge = box(top);
    lv_obj_set_size(w.recBadge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(w.recBadge, 3, 0);
    lv_obj_set_style_pad_hor(w.recBadge, 5, 0);
    lv_obj_set_style_pad_ver(w.recBadge, 1, 0);
    w.recLbl = label(w.recBadge, "STOP", &lv_font_montserrat_14, C_DARK);
    w.bpm = label(top, "90 BPM", &lv_font_montserrat_14, C_TEXT);
    lv_obj_set_style_radius(w.bpm, 3, 0);
    lv_obj_set_style_pad_hor(w.bpm, 3, 0);
    w.dots = box(top);
    lv_obj_set_size(w.dots, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    row(w.dots, 2, LV_FLEX_ALIGN_CENTER);
    for (auto*& d : w.dot) {
        d = box(w.dots);
        lv_obj_set_size(d, 9, 6);
        lv_obj_set_style_radius(d, 1, 0);
        bg(d, C_SEQ);
    }
    w.seqLbl = label(top, "", &lv_font_montserrat_10, C_MUTED);
    lv_obj_t* spacer = box(top);
    lv_obj_set_size(spacer, 1, 1);
    lv_obj_set_flex_grow(spacer, 1);
    w.voices = label(top, "", &lv_font_montserrat_10, C_TEXT);

    // Source row (a tap opens what it names).
    lv_obj_t* src = box(w.root);
    lv_obj_set_size(src, lv_pct(100), 22);
    lv_obj_set_style_pad_hor(src, 8, 0);
    row(src, 8, LV_FLEX_ALIGN_END);
    lv_obj_add_flag(src, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(src, sourceClicked, LV_EVENT_CLICKED, nullptr);
    w.srcName = label(src, "", &lv_font_montserrat_16, C_SEQ);
    lv_label_set_long_mode(w.srcName, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(w.srcName, 170, 0);
    lv_obj_set_height(w.srcName, lv_font_get_line_height(&lv_font_montserrat_16));   // one line, dotted when longer
    w.srcInfo = label(src, "", &lv_font_montserrat_10, C_MUTED);
    lv_label_set_long_mode(w.srcInfo, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(w.srcInfo, 1);
    lv_obj_set_style_pad_bottom(w.srcInfo, 2, 0);

    // Content.
    w.content = box(w.root);
    lv_obj_set_width(w.content, lv_pct(100));
    lv_obj_set_flex_grow(w.content, 1);
    lv_obj_set_style_pad_hor(w.content, 8, 0);
    lv_obj_set_flex_flow(w.content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(w.content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(w.content, 4, 0);

    // Actions.
    lv_obj_t* acts = box(w.root);
    lv_obj_set_size(acts, lv_pct(100), 26);
    lv_obj_set_style_pad_hor(acts, 8, 0);
    row(acts, 4, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < 4; ++i) {
        w.actBtn[i] = button(acts, "", &w.actLbl[i], &lv_font_montserrat_14);
        lv_obj_add_event_cb(w.actBtn[i], actionClicked, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }

    // Tabs.
    lv_obj_t* tabs = box(w.root);
    lv_obj_set_size(tabs, lv_pct(100), 32);
    lv_obj_set_style_pad_hor(tabs, 8, 0);
    row(tabs, 4, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < kTabButtons; ++i) {
        w.tabBtn[i] = button(tabs, kTabLabel[i], &w.tabLbl[i], &lv_font_montserrat_10);
        lv_obj_add_event_cb(w.tabBtn[i], tabClicked, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }

    // A message over the content's bottom.
    w.toast = label(w.root, "", &lv_font_montserrat_14, C_TEXT);
    lv_obj_add_flag(w.toast, LV_OBJ_FLAG_FLOATING);
    bg(w.toast, 0x23262C);
    lv_obj_set_style_radius(w.toast, 4, 0);
    lv_obj_set_style_pad_hor(w.toast, 8, 0);
    lv_obj_set_style_pad_ver(w.toast, 3, 0);
    lv_obj_align(w.toast, LV_ALIGN_BOTTOM_MID, 0, -68);
    show(w.toast, false);

    buildOverlay();

    // The encoder: one object, always editing, so a turn is a key here.
    w.input = box(w.root);
    lv_obj_add_flag(w.input, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(w.input, 1, 1);
    lv_obj_add_flag(w.input, LV_OBJ_FLAG_SCROLLABLE);
    s_group = lv_group_create();
    lv_group_add_obj(s_group, w.input);
    lv_obj_add_event_cb(w.input, onEncoderKey, static_cast<lv_event_code_t>(LV_EVENT_KEY | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_add_event_cb(w.input, onEncoderLong, LV_EVENT_LONG_PRESSED, nullptr);
    if (lv_indev_t* nav = crosspad_gui::getGuiPlatform().getNavigationEncoder()) {
        s_prevGroup = lv_indev_get_group(nav);
        lv_indev_set_group(nav, s_group);
    }
    lv_group_focus_obj(w.input);
    lv_group_set_editing(s_group, true);

    s_backToken = crosspad_gui::ui_back_push(onPowerBack, nullptr);

    if (!s_padLogic) {
        s_padLogic = std::make_shared<BeatPadLogic>();
        crosspad::getPadManager().registerPadLogic(kPadLogicName, s_padLogic);
    }
    u.ledsStale = true;
    setTab(kTabDrums);   // "Jeden klik w BĘBNY i grasz": start where the playing is
    s_timer = lv_timer_create(tick, kTickMs, nullptr);
    std::printf("[BeatFlow] ready\n");
    return w.root;
}

void lv_DestroyBeatFlow(lv_obj_t* root) {
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = nullptr;
    }
    if (s_engine) cmd(CmdType::Stop);
    if (s_ui->tab == kTabRec && tools()) tools()->releaseInput();
    s_ui->tab = kTabDrums;
    crosspad_gui::ui_back_remove(s_backToken);
    s_backToken = 0;
    if (lv_indev_t* nav = crosspad_gui::getGuiPlatform().getNavigationEncoder()) lv_indev_restore_group(nav, s_prevGroup);
    if (s_group) {
        lv_group_delete(s_group);
        s_group = nullptr;
    }
    w = Widgets{};
    if (root) lv_obj_delete_async(root);
}

} // namespace

REGISTER_APP_PL(BeatFlow, nullptr, crosspad_gui::resolveAppIcon("beatflow.png"), lv_CreateBeatFlow, lv_DestroyBeatFlow,
                nullptr, nullptr, nullptr, 0, kPadLogicName)

#endif // USE_LVGL
