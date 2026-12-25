// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file BeatFlowApp.cpp
 * @brief Beat Flow: a beat in a few minutes on one loop, from the sounds the
 *        studio's apps make. The one app of the beatflow firmware kit.
 *
 * The screen is five zones that touch each other, edge to edge: the top bar
 * (PLAY, BPM, the sequence, the menu), what the tab plays with, its content,
 * four keys, seven tabs. A touch acts the moment it lands.
 *
 * The encoder walks over everything on the screen in reading order (objects());
 * a click does what a touch does; on a value it opens it -- turn, click to
 * leave. A hold is PLAY / STOP on every tab, the power button one step back.
 * A tab opens with the encoder on its first key: REC where there is one.
 *
 * The sequencer runs inside the audio node (BeatEngine, sample-exact), every
 * sound plays from PSRAM (RamSampler), the card is the worker's
 * (BeatFlowWorker). This file is the screen, the pads, the encoder and the
 * LEDs, on an lv_timer on the LVGL thread. A zone is drawn again only when
 * what it shows has changed: the panel is slow, and a screen redrawn all the
 * time leaves no time to read the touch.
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
#include <vector>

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
#include <crosspad/platform/IFileSystem.hpp>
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
constexpr uint32_t kMaxRecMs = 180000;      // a take stops itself here: as long a sample as SLICER takes

/* ── Palette: black, one accent; colours belong to sounds ──────────────── */
constexpr uint32_t C_BG = 0x000000, C_KEY = 0x17191C, C_LINE = 0x2C3035, C_TEXT = 0xF2F3EE, C_MUTED = 0x9AA0A6;
constexpr uint32_t C_LOW = 0x5C6268, C_DARK = 0x0A0C08, C_ACCENT = 0xD0F009, C_REC = 0xFF453A, C_PLAY = 0x3FD06A;
constexpr uint32_t C_DRUMS = 0xFF9A2E, C_SNARE = 0x5AA2FF, C_HAT = 0xF0DC4E, C_PERC = 0xB18CFF, C_FX = 0x3FD6A0;
constexpr uint32_t C_SAMPLE = 0xFF7461, C_BASS = 0x9C8CFF, C_PITCH = 0xFF8AD8, C_SEQ = 0x7FD6FF, C_MIX = 0x3CC7B4;

enum Tab : uint8_t { kTabDrums = 0, kTabRec, kTabSample, kTabBass, kTabPitch, kTabSeq, kTabMix, kTabCount };
constexpr uint32_t kTabAccent[kTabCount] = {C_DRUMS, C_REC, C_SAMPLE, C_BASS, C_PITCH, C_SEQ, C_MIX};
constexpr const char* kTabLabel[kTabCount] = {"BĘBNY", "REC", "SLICER", "808", "PITCH", "SEKW", "MIX"};
/// MIX's four pages, its keys.
enum Page : uint8_t { kPageTracks = 0, kPagePads, kPageMaster, kPageFx, kPageCount };
constexpr const char* kPageLabel[kPageCount] = {"ŚCIEŻKI", "PADY", "MASTER", "EFEKTY"};
enum PadParam : uint8_t { kPadLevel = 0, kPadPan, kPadTune, kPadParams };
constexpr const char* kPadParamLabel[kPadParams] = {"GŁOŚNOŚĆ", "PAN", "STRÓJ"};
constexpr const char* kKnobLabel[kMasterKnobs] = {"DOCISK", "BRUD", "DÓŁ", "GÓRA", "SZEROKOŚĆ", "GŁOŚNO"};
constexpr const char* kFxLabel[kMasterFxCount] = {"LOWPASS", "HIGHPASS", "TELEFON", "CRUSH", "STUT 1/4", "STUT 1/8",
                                                  "STUT 1/16", "STUT 1/32", "TAPE STOP", "REVERSE", "GATE 1/8",
                                                  "GATE 1/16", "ECHO", "DUB", "PUMP", "CISZA"};
constexpr uint32_t kFxColor[4] = {C_SEQ, C_HAT, C_SAMPLE, C_PERC};   // a row of pads each
constexpr uint32_t kTrackColor[kTracks] = {C_DRUMS, C_SAMPLE, C_BASS, C_PITCH};
constexpr const char* kTrackName[kTracks] = {"BĘBNY", "SLICER", "808", "PITCH"};
/// The track a tab's pads play; -1 where they do something else.
constexpr int trackOf(uint8_t tab) {
    return tab == kTabDrums ? kDrums : tab == kTabSample ? kSample : tab == kTabBass ? kBass : tab == kTabPitch ? kPitch : -1;
}
constexpr uint32_t kAutosaveMs = 2000;      // stopped and untouched this long: the beat is saved
constexpr uint32_t kTapMs = 200;            // REC: a pad let go sooner only plays

constexpr const char* kDrumLabel[16] = {"KICK",  "SNARE", "CLAP",  "RIM",   "KICK 2", "SNARE 2", "HAT",   "OPEN HAT",
                                        "KICK 3", "GHOST", "HAT 2", "PERC", "TOM L",  "TOM H",   "CRASH", "FX"};
constexpr uint32_t kDrumColor[16] = {C_DRUMS, C_SNARE, C_SNARE, C_SNARE, C_DRUMS, C_SNARE, C_HAT, C_HAT,
                                     C_DRUMS, C_SNARE, C_HAT,   C_PERC,  C_PERC,  C_PERC,  C_FX,  C_FX};
constexpr const char* kSeqNames[] = {"", "INTRO", "ZWROTKA", "REFREN", "BRIDGE", "BREAK", "DROP", "OUTRO"};
constexpr const char* kScaleName[] = {"moll", "dur", "dorycka", "penta moll"};
constexpr const char* kNoteName[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
constexpr const char* kQuantName[] = {"Q OFF", "Q 1/8", "Q 1/16", "Q 1/16T"};
constexpr const char* kChopName[] = {"TNIJ 16", "TNIJ 8", "TNIJ AUTO", "RĘCZNIE"};

/* ── The engine, the node, the worker ─────────────────────────────────── */

BeatEngine* s_engine = nullptr;
BeatPlayer* s_player = nullptr;
Worker* s_worker = nullptr;      // made with the engine: 15 kB, which internal RAM has not to spare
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

/// What the pads do, for their own task: the track they play, or one of these.
enum : int8_t { kPadsScreen = -1, kPadsFx = -2 };
std::atomic<int8_t> s_padsDo{kDrums};
std::atomic<uint8_t> s_scale{0}, s_root{36}, s_pitchRoot{60};
std::atomic<uint16_t> s_heldNote[16];      // the track << 8 | the note a held pad plays
std::atomic<uint16_t> s_heldFx{0};         // the effects held by pads, not by the screen
SemaphoreHandle_t s_padLock = nullptr;     // the pads' producers: STM task, HIL verbs

struct PadEv {
    uint8_t pad;
    uint8_t vel;       // 0: release
    int32_t whole;     // where the sample was, played whole (TNIJ RĘKĄ); -1 not
};
constexpr int kPadRing = 32;
PadEv s_padRing[kPadRing];
int s_padHead = 0, s_padTail = 0;          // under s_padLock

uint32_t nowMs() { return static_cast<uint32_t>(crosspad::getClock().getTimeUs() / 1000); }

void pushPadEv(uint8_t pad, uint8_t vel) {
    const int next = (s_padHead + 1) % kPadRing;
    if (next != s_padTail) {
        s_padRing[s_padHead] = {pad, vel, s_player->sampler().wholeAt()};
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
        const int8_t does = s_padsDo.load();
        if (does == kPadsFx) {
            s_heldFx.fetch_or((uint16_t)(1u << pad));
            s_player->master().holdFx(pad, true);
        } else if (does == kBass || does == kPitch) {
            const uint8_t note = noteForPad((uint8_t)does, pad);
            s_heldNote[pad].store((uint16_t)(does << 8 | note));
            s_engine->pushHit(Hit{(uint8_t)does, note, vel});
        } else if (does >= 0) {
            s_engine->pushHit(Hit{(uint8_t)does, pad, vel});
        }
        pushPadEv(pad, vel);
        xSemaphoreGive(s_padLock);
    }
    void onPadRelease(crosspad::PadManager&, uint8_t pad) override {
        if (pad >= 16 || !s_engine) return;
        xSemaphoreTake(s_padLock, portMAX_DELAY);
        const uint16_t held = s_heldNote[pad].exchange(0);
        if (held) s_engine->pushHit(Hit{(uint8_t)(held >> 8), (uint8_t)held, 0});
        if (s_heldFx.fetch_and((uint16_t)~(1u << pad)) & (1u << pad)) s_player->master().holdFx(pad, false);
        pushPadEv(pad, 0);
        xSemaphoreGive(s_padLock);
    }
    void onPadPressure(crosspad::PadManager&, uint8_t, uint8_t) override {}
};
std::shared_ptr<BeatPadLogic> s_padLogic;

/* ── Screen state (LVGL thread) ───────────────────────────────────────── */

enum class RecIn : uint8_t { Off, Recording, Waiting };
enum class Picker : uint8_t { None, Kit, Bass, Pitch, Sample, PadFile, Beat, Menu, Clear };
enum class Confirm : uint8_t { None, NewBeat, Leave };
/// What waits for the beat to be on the card.
enum class After : uint8_t { None, NewBeat, Open, Leave };

/// Something the encoder can stand on and a finger can touch.
enum class Obj : uint8_t { Play, Bpm, Sequence, Menu, Name, Chip, Item, Key, Tab };
struct Ref {
    Obj o = Obj::Key;
    uint8_t i = 0;
    bool operator==(const Ref& r) const { return o == r.o && i == r.i; }
};

struct Ui {
    Tab tab = kTabDrums;
    Page page = kPageTracks;
    PadParam padParam = kPadLevel;
    Ref focus;
    bool edit = false;           // the encoder turns the focus's value
    bool swallowEnter = false;   // the click LVGL sends after a long press
    bool copyArmed = false;
    int sliceSel = 0, drumSel = 0, trackSel = 0;
    int noteSel[2] = {};         // 808, PITCH
    uint8_t fxAmount = 60;
    BeatMeta meta;
    // REC: a take to SLICER (recPad -1), or to the pad held down.
    RecIn recIn = RecIn::Off;
    int recPad = -1;
    bool recDrop = false;        // let go at once: the pad was only played
    crosspad::RecInput recSrc = crosspad::RecInput::Line;
    uint32_t recStart = 0;
    float peak = 0;              // REC's meter, falling
    bool handCut = false;        // TNIJ RĘKĄ: the sample plays, the pads cut it
    uint32_t handAt = 0;
    Slices hand;
    Picker picker = Picker::None;
    int pickSel = 0;
    uint32_t pickAt = 0;         // the last turn: a file is heard once it rests
    std::string heard;
    Confirm confirm = Confirm::None;
    std::string toast;
    uint32_t toastUntil = 0;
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
    // A finger on a value: from where, and what it was.
    Ref drag;
    bool dragging = false;
    int32_t dragX = 0;
    int dragFrom = 0;
    int touchFx = -1;            // the effect the finger holds
    // Freezes handed to the engine: held until it lets go, then back to the worker.
    const FrozenAudio* frozenHeld[kTracks] = {};
    bool frozenSeen[kTracks] = {};
    const FrozenAudio* frozenRetired[kTracks] = {};
};
Ui* s_ui = nullptr;
Seq* s_seq = nullptr;            // the sequence on screen, a copy (PSRAM)

/* ── Zones ─────────────────────────────────────────────────────────────── */

constexpr int32_t kW = 320, kTopH = 32, kHeadH = 28, kKeysH = 38, kTabsH = 40;
constexpr int32_t kContentY = kTopH + kHeadH, kContentH = 240 - kTopH - kHeadH - kKeysH - kTabsH;   // 102

struct Cell {
    int16_t x = 0, w = 0;
    std::string text;
    uint32_t bg = C_KEY, fg = C_TEXT;
    Ref ref;
    bool small = false, left = false;
};
struct Zone {
    lv_obj_t* obj = nullptr;
    std::vector<Cell> cells;
    uint32_t key = 0;
};
enum : int { kZTop = 0, kZHead, kZKeys, kZTabs, kZones };
Zone s_zone[kZones];
lv_obj_t *s_screen = nullptr, *s_input = nullptr, *s_content = nullptr, *s_overlay = nullptr;
uint32_t s_contentKey = 0, s_overlayKey = 0;
lv_group_t* s_group = nullptr;
lv_group_t* s_prevGroup = nullptr;
lv_timer_t* s_timer = nullptr;
uint32_t s_backToken = 0;

struct Hash {
    uint32_t k = 2166136261u;
    void add(uint32_t v) { k = (k ^ v) * 16777619u; k ^= k >> 13; }
    void add(const std::string& s) { for (char c : s) add((uint8_t)c); add(0x100); }
};

const lv_font_t* const kFont = &lv_font_montserrat_14;
const lv_font_t* const kSmall = &lv_font_montserrat_10;

uint32_t dim(uint32_t c, int div) {
    return (((c >> 16) & 0xFF) / div) << 16 | (((c >> 8) & 0xFF) / div) << 8 | ((c & 0xFF) / div);
}

void rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color, int32_t radius = 0) {
    if (x2 < x1 || y2 < y1) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

void frame(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color) {
    rect(layer, x1, y1, x2, y1 + 1, color);
    rect(layer, x1, y2 - 1, x2, y2, color);
    rect(layer, x1, y1, x1 + 1, y2, color);
    rect(layer, x2 - 1, y1, x2, y2, color);
}

int32_t textW(const std::string& t, const lv_font_t* f) { return lv_text_get_width(t.c_str(), (uint32_t)t.size(), f, 0); }

/// @p t cut to @p width with dots when it is longer.
std::string fit(std::string t, const lv_font_t* f, int32_t width) {
    if (textW(t, f) <= width) return t;
    while (!t.empty() && textW(t + "...", f) > width) {
        while (!t.empty() && ((uint8_t)t.back() & 0xC0) == 0x80) t.pop_back();
        if (!t.empty()) t.pop_back();
    }
    return t + "...";
}

/// One line in [x, x + width), on the middle of [y, y + h).
void write(lv_layer_t* layer, int32_t x, int32_t y, int32_t width, int32_t h, const std::string& t, uint32_t color,
           const lv_font_t* f = kFont, lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
    const std::string s = fit(t, f, width);
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = s.c_str();
    d.text_local = 1;
    d.font = f;
    d.color = lv_color_hex(color);
    d.align = align;
    const int32_t lh = lv_font_get_line_height(f), top = y + (h - lh) / 2;
    lv_area_t a = {x, top, x + width - 1, top + lh - 1};
    lv_draw_label(layer, &d, &a);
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
    s_ui->toast = text;
    s_ui->toastUntil = nowMs() + kToastMs;
}

std::string noteName(int note) { return std::string(kNoteName[note % 12]) + std::to_string(note / 12 - 2); }

uint8_t scaleSteps(Scale s) { return s == Scale::MinorPenta ? 5 : 7; }

const char* recSrcName(crosspad::RecInput in) {
    switch (in) {
        case crosspad::RecInput::Mic: return "MIC";
        case crosspad::RecInput::Usb: return "USB";
        case crosspad::RecInput::MicLine: return "MIC+LINE";
        default: return "LINE IN";
    }
}

crosspad::ISampleTools* tools() { return crosspad::getPlatformServices().sampleTools; }

/// The mix as the beat has it: tracks, pads, master.
void applyLevels() {
    for (uint8_t t = 0; t < kTracks; ++t) s_player->setLevel(t, s_ui->meta.level[t] / 100.0f);
    for (uint8_t p = 0; p < kPads; ++p) s_player->sampler().setPadMix(p, s_ui->meta.pads[p]);
    s_player->master().set(s_ui->meta.master);
}

/// The key moves for 808 and PITCH together.
void applyKey() {
    const BeatMeta& m = s_ui->meta;
    s_scale.store((uint8_t)m.scale);
    s_root.store(m.root);
    s_pitchRoot.store((uint8_t)std::min(m.root + 12 * m.pitchOct, 96));
}

uint8_t noteTrack() { return s_ui->tab == kTabPitch ? kPitch : kBass; }
int noteIndex() { return s_ui->tab == kTabPitch ? 1 : 0; }
uint8_t noteRoot() { return (noteTrack() == kPitch ? s_pitchRoot : s_root).load(); }
int sliceCount() { return s_ui->view.hasSample ? s_ui->view.slices.count : 0; }

/// The keys of a tab: the pads' four tabs end with CLEAR PAD and CLEAR ALL.
int keyCount(uint8_t tab) { return tab == kTabDrums ? 5 : trackOf(tab) >= 0 ? 6 : 4; }

/// The pads' job on this tab.
void applyPads() {
    const Ui& u = *s_ui;
    int8_t does = (int8_t)trackOf(u.tab);
    if (u.tab == kTabMix) does = u.page == kPageFx ? (int8_t)kPadsFx : u.page == kPagePads ? (int8_t)kDrums : (int8_t)kPadsScreen;
    if (u.handCut || u.copyArmed) does = kPadsScreen;
    s_padsDo.store(does);
}

void setTab(Tab t);
void openPicker(Picker p);
void closeOverlay();
void applyInput();
bool usbAudioOn();

void nextRecInput(int d) {
    static constexpr crosspad::RecInput kInputs[] = {crosspad::RecInput::Line, crosspad::RecInput::Mic,
                                                     crosspad::RecInput::MicLine, crosspad::RecInput::Usb};
    Ui& u = *s_ui;
    if (u.recIn != RecIn::Off) return;
    int at = 0;
    for (int i = 0; i < 4; ++i)
        if (kInputs[i] == u.recSrc) at = i;
    u.recSrc = kInputs[(at + d + 4) % 4];
    applyInput();
}

/// The input REC stands on, metered from now on.
void applyInput() {
    crosspad::ISampleTools* t = tools();
    if (!t) { toast("brak wejścia audio w tym firmware"); return; }
    if (s_ui->recSrc == crosspad::RecInput::Usb && !t->inputAvailable(crosspad::RecInput::Usb)) {
        t->releaseInput();
        toast("USB: włącz MIDI + AUDIO w MENU");
        return;
    }
    if (!t->selectInput(s_ui->recSrc)) toast("to wejście jest zajęte");
}

/* ── Values: everything a turn or a finger can move ───────────────────── */

struct Value {
    int v = 0, lo = 0, hi = 0, step = 1;
    bool ok() const { return hi > lo; }
};

/// The pad a cell of the 4 x 4 pages stands for: as the pads lie, pad 1 bottom left.
int padOfCell(int i) { return (3 - i / 4) * 4 + i % 4; }
int cellOfPad(int p) { return (3 - p / 4) * 4 + p % 4; }

Value valueOf(Ref r) {
    const Ui& u = *s_ui;
    switch (r.o) {
        case Obj::Bpm: return {(int)std::lround(u.st.bpm), 40, 240, 1};
        case Obj::Chip:
            if (u.tab == kTabDrums) return {u.st.swing, 0, 100, 5};
            if (u.tab == kTabSample && sliceCount()) return {0, -1, 1, 1};
            if (u.tab == kTabBass || u.tab == kTabPitch) return {u.meta.root, 24, 60, 1};
            if (u.tab == kTabMix && u.page == kPageFx) return {u.fxAmount, 0, 100, 5};
            return {};
        case Obj::Key:
            if (r.i == 3 && u.tab == kTabPitch) return {u.meta.pitchOct, 0, kPitchOctMax, 1};
            if (r.i == 3 && u.tab == kTabBass) return {u.meta.root / 12, 2, 4, 1};
            return {};
        case Obj::Item:
            if (u.tab == kTabSample && sliceCount()) return {u.sliceSel, 0, sliceCount() - 1, 1};
            if (u.tab != kTabMix) return {};
            if (u.page == kPageTracks && r.i % 3 == 0) return {u.meta.level[r.i / 3], 0, 100, 2};
            if (u.page == kPageMaster) return {u.meta.master.knob[r.i], 0, 100, 2};
            if (u.page == kPagePads) {
                const PadMix& m = u.meta.pads[padOfCell(r.i)];
                if (u.padParam == kPadLevel) return {m.level, 0, kPadLevelMax, 5};
                if (u.padParam == kPadPan) return {m.pan, -50, 50, 5};
                return {m.semis, -12, 12, 1};
            }
            return {};
        default: return {};
    }
}

void setValue(Ref r, int v) {
    Ui& u = *s_ui;
    const Value was = valueOf(r);
    if (!was.ok()) return;
    v = std::clamp(v, was.lo, was.hi);
    switch (r.o) {
        case Obj::Bpm: cmd(CmdType::SetBpm, 0, 0, (float)v); break;
        case Obj::Chip:
            if (u.tab == kTabDrums) cmd(CmdType::SetSwing, (uint8_t)v);
            else if (u.tab == kTabSample) {
                const int32_t step = std::max<int32_t>(64, (int32_t)(u.view.sampleFrames / 1000));
                if (v) s_worker->moveCut(u.sliceSel, v * step);
            } else if (u.tab == kTabMix) {
                u.fxAmount = (uint8_t)v;
                s_player->master().setAmount(u.fxAmount);
            } else {
                u.meta.root = (uint8_t)v;
                applyKey();
            }
            break;
        case Obj::Key:
            if (u.tab == kTabPitch) {
                u.meta.pitchOct = (uint8_t)v;
            } else {   // the 808's octave; PITCH stays where it sounds
                const int d = v - was.v, root = std::clamp(u.meta.root + 12 * d, 24, 60);
                u.meta.pitchOct = (uint8_t)std::clamp(u.meta.pitchOct - (root - u.meta.root) / 12, 0, kPitchOctMax);
                u.meta.root = (uint8_t)root;
            }
            applyKey();
            break;
        case Obj::Item:
            if (u.tab == kTabSample) { u.sliceSel = v; break; }
            if (u.page == kPageTracks) {
                u.trackSel = r.i / 3;
                u.meta.level[r.i / 3] = (uint8_t)v;
            } else if (u.page == kPageMaster) {
                u.meta.master.knob[r.i] = (uint8_t)v;
            } else {
                PadMix& m = u.meta.pads[padOfCell(r.i)];
                if (u.padParam == kPadLevel) m.level = (uint8_t)v;
                else if (u.padParam == kPadPan) m.pan = (int8_t)v;
                else m.semis = (int8_t)v;
            }
            applyLevels();
            break;
        default: break;
    }
}

/* ── Saving ────────────────────────────────────────────────────────────── */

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
    for (const PadMix& m : u.meta.pads) mix((uint32_t)m.level << 16 | (uint32_t)(uint8_t)m.pan << 8 | (uint8_t)m.semis);
    for (uint8_t v : u.meta.master.knob) mix(v);
    mix(u.meta.master.on);
    mix(u.view.padsRev);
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
    s_worker->save(s_ui->meta, quiet);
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
    if (!blank) blank = static_cast<BeatData*>(::operator new(sizeof(BeatData), std::nothrow));
    if (!blank) return;
    new (blank) BeatData();      // built where it lies: over 100 kB, no stack here holds a copy
    blank->seqs[0].used = true;
    blank->bpm = s_ui->st.bpm;
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = blank;
    s_engine->pushCmd(c);
    freshName();
    s_worker->clearSample();
    s_ui->adoptAt = nowMs() + 500;
    toast("nowy beat");
}

void runAfter() {
    Ui& u = *s_ui;
    const After a = u.after;
    u.after = After::None;
    if (a == After::NewBeat) newBeat();
    else if (a == After::Open) s_worker->openBeat(u.openNext);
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

/* ── What a key, a touch, a click does ─────────────────────────────────── */

void recClick();
void hearLane(int i);

void startHandCut() {
    Ui& u = *s_ui;
    if (!u.view.hasSample) { toast("najpierw nagraj albo wybierz plik"); return; }
    if (u.handCut) {             // done: what was cut so far
        u.handCut = false;
        s_engine->pushHit(Hit{kSample, (uint8_t)std::min(u.sliceSel, 15), 1});   // the whole sample stops
        if (u.hand.count > 1) s_worker->setCuts(u.hand);
        else toast("bez zmian: uderzaj w pady, gdy sampel gra");
        applyPads();
        return;
    }
    if (u.st.playing) cmd(CmdType::Stop);
    u.handCut = true;
    u.handAt = nowMs();
    u.hand = Slices{};
    u.hand.count = 1;            // pad 1 is the start
    u.hand.end = u.view.sampleFrames;
    applyPads();
    s_engine->pushHit(Hit{kSample, SoundSet::kWhole, 110});
    toast("TNIJ: uderzaj w pady w rytmie sampla");
}

/// The chosen pad's hits (its slice's, its note's) out of this sequence.
void clearPad() {
    Ui& u = *s_ui;
    const uint8_t t = (uint8_t)trackOf(u.tab);
    const int pad = t == kDrums ? u.drumSel : t == kSample ? u.sliceSel : u.noteSel[noteIndex()];
    cmd(CmdType::ClearPad, t, isMelodic(t) ? noteForPad(t, (uint8_t)pad) : (uint8_t)pad);
    char b[48];
    std::snprintf(b, sizeof b, "wyczyszczono pad %d %s", pad + 1, t == kDrums ? kDrumLabel[pad] : "");
    toast(b);
}

/// The pad's name: its own sound's, else what the kit has there.
std::string padName(int p) {
    const Worker::View& v = s_ui->view;
    return v.ownPads & (1u << p) ? v.padName[p] : kDrumLabel[p];
}

std::string keyLabel(int i) {
    const Ui& u = *s_ui;
    if (trackOf(u.tab) >= 0 && i >= keyCount(u.tab) - 2) return i == keyCount(u.tab) - 1 ? "CLEAR\nALL" : "CLEAR\nPAD";
    switch (u.tab) {
        case kTabDrums: {
            const char* a[3] = {u.st.rec == kDrums ? "STOP" : "REC", "UNDO", kQuantName[(int)u.st.quant]};
            return a[i];
        }
        case kTabRec: {
            const char* a[4] = {u.recIn == RecIn::Recording ? "STOP" : "NAGRAJ", "WEJŚCIE", "SLICER", "BĘBNY"};
            return a[i];
        }
        case kTabSample: {
            const char* a[4] = {u.st.rec == kSample ? "STOP" : "REC", "UNDO", kChopName[std::min<int>((int)u.view.chopMode, 3)],
                                u.handCut ? "GOTOWE" : "TNIJ\nRĘKĄ"};
            return a[i];
        }
        case kTabBass:
        case kTabPitch:
            if (i == 0) return u.st.rec == noteTrack() ? "STOP" : "REC";
            if (i == 1) return "UNDO";
            if (i == 2) return kScaleName[(int)u.meta.scale];
            return "OKT " + std::to_string(noteRoot() / 12 - 2);
        case kTabSeq: {
            const char* a[4] = {"NOWA", u.copyArmed ? "NA PAD..." : "KOPIUJ", "+ ŁAŃCUCH", u.st.chainOn ? "ŁAŃC. ON" : "ŁAŃC. OFF"};
            return a[i];
        }
        default: return kPageLabel[i];
    }
}

void tapKey(int i) {
    Ui& u = *s_ui;
    switch (u.tab) {
        case kTabRec:
            if (i == 0) recClick();
            else if (i == 1) nextRecInput(1);
            else setTab(i == 2 ? kTabSample : kTabDrums);
            return;
        case kTabSeq:
            if (i == 0) cmd(CmdType::NewSeq);
            else if (i == 1) {
                u.copyArmed = !u.copyArmed;
                applyPads();
                if (u.copyArmed) toast("wybierz miejsce: pad 1-8 albo kratka");
            } else if (i == 2) {
                cmd(CmdType::ChainAdd, u.st.current, 1);
                toast((std::string("łańcuch + ") + (char)('A' + u.st.current)).c_str());
            } else {
                ChainStep steps[kChainMax];
                if (!u.st.chainOn && !s_engine->readChain(steps)) toast("łańcuch pusty: + ŁAŃCUCH dodaje sekwencję");
                else cmd(CmdType::Chain, 0, u.st.chainOn ? 0 : 1);
            }
            return;
        case kTabMix:
            u.page = (Page)i;
            u.edit = false;
            applyPads();
            u.ledsStale = true;
            return;
        default: break;
    }
    if (i == keyCount(u.tab) - 1) {
        openPicker(Picker::Clear);
        return;
    }
    if (i == keyCount(u.tab) - 2) {
        clearPad();
        return;
    }
    if (i == 0) {
        if (u.handCut) startHandCut();
        cmd(CmdType::Record, (uint8_t)trackOf(u.tab));   // again on the same track: recording ends, the loop plays on
    } else if (i == 1) cmd(CmdType::Undo);
    else if (u.tab == kTabDrums) {
        cmd(CmdType::SetQuant, (uint8_t)(((int)u.st.quant + 1) % 4));
    } else if (u.tab == kTabSample) {
        if (i == 2) s_worker->rechop((ChopMode)(((int)u.view.chopMode + 1) % (int)ChopMode::Hand));
        else startHandCut();
    } else if (i == 2) {
        u.meta.scale = (Scale)(((int)u.meta.scale + 1) % (int)Scale::Count);
        applyKey();
    }
}

void chooseSeq(uint8_t s) {
    Ui& u = *s_ui;
    if (u.copyArmed) {
        if (s != u.st.current) cmd(CmdType::CopySeq, u.st.current, s);
        u.copyArmed = false;
        applyPads();
        toast((std::string("skopiowano ") + (char)('A' + u.st.current) + " > " + (char)('A' + s)).c_str());
        return;
    }
    BeatEngine::SeqInfo info;
    s_engine->readSeqInfo(s, info);
    if (!info.used) { toast("pusta: NOWA albo KOPIUJ"); return; }
    cmd(u.st.playing ? CmdType::Queue : CmdType::Select, s);
}

void nextBars() { cmd(CmdType::SetBars, s_ui->st.current, s_ui->st.bars == 1 ? 2 : s_ui->st.bars == 2 ? 4 : 1); }

/// A click or a touch on something that is not a value.
void act(Ref r) {
    Ui& u = *s_ui;
    switch (r.o) {
        case Obj::Play: cmd(u.st.playing ? CmdType::Stop : CmdType::Play); break;
        case Obj::Sequence: setTab(kTabSeq); break;
        case Obj::Menu: openPicker(Picker::Menu); break;
        case Obj::Tab: setTab((Tab)r.i); break;
        case Obj::Key: tapKey(r.i); break;
        case Obj::Name:
            switch (u.tab) {
                case kTabDrums: openPicker(Picker::Kit); break;
                case kTabSample: openPicker(Picker::Sample); break;
                case kTabBass: openPicker(Picker::Bass); break;
                case kTabPitch: openPicker(Picker::Pitch); break;
                case kTabRec: openPicker(Picker::Sample); break;
                default: openPicker(u.tab == kTabMix && u.page == kPagePads ? Picker::PadFile : Picker::Beat); break;
            }
            break;
        case Obj::Chip:
            if (u.tab == kTabSeq) nextBars();
            else if (u.tab == kTabRec) nextRecInput(1);
            else if (u.tab == kTabMix && u.page == kPageMaster) {
                u.meta.master.on = !u.meta.master.on;
                applyLevels();
            } else if (u.tab == kTabMix && u.page == kPagePads) {
                u.padParam = (PadParam)((u.padParam + 1) % kPadParams);
            } else if (u.tab == kTabMix && u.page == kPageTracks) {
                if (u.st.frozen[u.trackSel]) cmd(CmdType::Freeze, (uint8_t)u.trackSel);
                else s_worker->freeze((uint8_t)u.trackSel, u.st.current, u.meta.pads);
            }
            break;
        case Obj::Item:
            if (u.tab == kTabDrums) {
                hearLane(r.i);
            } else if (u.tab == kTabSeq) chooseSeq(r.i);
            else if (u.tab == kTabMix && u.page == kPageTracks) {
                u.trackSel = r.i / 3;
                if (r.i % 3 == 1) cmd(CmdType::Mute, (uint8_t)u.trackSel, u.st.mute[u.trackSel] ? 0 : 1);
                else if (r.i % 3 == 2) cmd(CmdType::Solo, (uint8_t)u.trackSel, u.st.solo[u.trackSel] ? 0 : 1);
            } else if (u.tab == kTabMix && u.page == kPageFx) {   // the encoder latches; a finger holds
                const uint8_t fx = (uint8_t)padOfCell(r.i);
                s_player->master().holdFx(fx, !(s_player->master().fx() & (1u << fx)));
            }
            break;
        default: break;
    }
}

/* ── REC ───────────────────────────────────────────────────────────────── */

bool startTake(int pad) {
    Ui& u = *s_ui;
    crosspad::ISampleTools* t = tools();
    if (!t || u.recIn != RecIn::Off) return false;
    if (u.recSrc == crosspad::RecInput::Usb && !t->inputAvailable(crosspad::RecInput::Usb)) {
        toast("USB: włącz MIDI + AUDIO w MENU");
        return false;
    }
    if (!t->startRecording()) {
        toast("nie mogę nagrywać z tego wejścia");
        return false;
    }
    u.recIn = RecIn::Recording;
    u.recPad = pad;
    u.recDrop = false;
    u.recStart = nowMs();
    return true;
}

void stopTake() {
    if (s_ui->recIn != RecIn::Recording) return;
    tools()->stopRecording();
    s_ui->recIn = RecIn::Waiting;
}

void recClick() {
    if (s_ui->recIn == RecIn::Off) startTake(-1);
    else stopTake();
}

/// A take is on the card: to the pad that was held, or cut to SLICER.
void takeDone(const crosspad::RecStatus& rs) {
    Ui& u = *s_ui;
    u.recIn = RecIn::Off;
    if (u.recDrop) {
        if (!rs.file.empty()) crosspad::getFileSystem().remove(rs.file.c_str());   // our own, a moment old
        return;
    }
    if (!rs.error.empty()) { toast(("nagranie: " + rs.error).c_str()); return; }
    if (rs.file.empty()) return;
    if (u.recPad >= 0) {
        u.drumSel = u.recPad;
        u.meta.pads[u.recPad] = PadMix{};
        applyLevels();
        s_worker->loadPad((uint8_t)u.recPad, rs.file, true);
        return;
    }
    s_worker->loadSample(rs.file);
    u.sliceSel = 0;
    setTab(kTabSample);   // straight to its cuts, on the pads
}

/* ── The menu, the lists, the questions ────────────────────────────────── */

/* The device's quick settings are the drawer's fields and calls, so both
 * firmwares keep one set of values: Out 1 is codec 1, Out 2 codec 0 with the
 * speakers on it, whose own is only the STM's amp gate. */
enum SettingRow : int { kSetSave, kSetNew, kSetOpen, kSetExport, kSetRename, kSetMetronome, kSetOut1, kSetOut2, kSetSpeaker,
                        kSetPads, kSetScreen, kSetUsb, kSetLeave, kSettingRows };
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
        case kSetSave: return "Zapisz teraz";
        case kSetNew: return "Nowy beat";
        case kSetOpen: return "Otwórz beat";
        case kSetExport: return "Eksport do WAV";
        case kSetRename: std::snprintf(b, sizeof b, "Nazwa sekwencji %c: %s", 'A' + st.current, s_seq->name[0] ? s_seq->name : "-"); break;
        case kSetUsb: std::snprintf(b, sizeof b, "USB: %s", usbAudioOn() ? "MIDI + AUDIO" : "MIDI + SERIAL"); break;
        case kSetOut1: std::snprintf(b, sizeof b, "Out 1: %u%%", cfg().masterFX.outVolumeCodec[1][0]); break;
        case kSetOut2: std::snprintf(b, sizeof b, "Out 2 i głośniki: %u%%", cfg().masterFX.outVolumeCodec[0][0]); break;
        case kSetSpeaker: std::snprintf(b, sizeof b, "Głośniki: %s", cfg().masterFX.speakersEnabled ? "TAK" : "NIE"); break;
        case kSetPads: std::snprintf(b, sizeof b, "Jasność padów: %u%%", (unsigned)cfg().RGBbrightness * 100 / 255); break;
        case kSetScreen: std::snprintf(b, sizeof b, "Jasność ekranu: %u%%", cfg().LCDbrightness); break;
        case kSetMetronome: std::snprintf(b, sizeof b, "Metronom przy REC: %s", st.metronome ? "TAK" : "NIE"); break;
        default: return "Wyjdź do pełnego firmware'u";
    }
    std::string t = b;
    if (s_settingEdit && i == s_ui->pickSel) t = "< " + t + " >";
    return t;
}

bool settingIsValue(int i) { return i == kSetOut1 || i == kSetOut2 || i == kSetPads || i == kSetScreen; }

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
    Ui& u = *s_ui;
    if (settingIsValue(i)) {
        s_settingEdit = !s_settingEdit;
        if (!s_settingEdit) saveDeviceSettings();   // NVS once the value is let go, as the drawer does
        return;
    }
    switch (i) {
        case kSetSave: closeOverlay(); saveBeat(false); break;
        case kSetNew: closeOverlay(); u.confirm = Confirm::NewBeat; break;
        case kSetOpen: openPicker(Picker::Beat); break;
        case kSetExport: closeOverlay(); s_worker->exportBeat(u.meta, u.st.current); break;
        case kSetRename: {
            constexpr int n = (int)(sizeof kSeqNames / sizeof *kSeqNames);
            int at = 0;
            for (int k = 0; k < n; ++k)
                if (!std::strcmp(s_seq->name, kSeqNames[k])) at = k;
            cmd(CmdType::Rename, u.st.current, 0, 0, kSeqNames[(at + 1) % n]);
            break;
        }
        case kSetUsb: {
            const bool audio = !usbAudioOn();
            // Persisted and applied by the platform: the board re-enumerates in the other profile.
            crosspad_gui::getGuiPlatform().setUsbAudioEnabled(audio);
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
        case kSetMetronome: cmd(CmdType::Metronome, 0, u.st.metronome ? 0 : 1); break;
        default: closeOverlay(); u.confirm = Confirm::Leave; break;
    }
}

/// CLEAR ALL's rows: from the least to everything.
enum ClearRow : int { kClearTrack, kClearSeq, kClearSound, kClearBeat };
int clearRow(int i) { return s_ui->tab != kTabDrums && i >= kClearSound ? kClearBeat : i; }

std::string clearText(int i) {
    const Ui& u = *s_ui;
    const std::string seq = std::string("sekwencja ") + (char)('A' + u.st.current);
    switch (clearRow(i)) {
        case kClearTrack: return std::string("Nuty: ") + kTrackName[trackOf(u.tab)] + ", " + seq;
        case kClearSeq: return "Nuty: wszystko, " + seq;
        case kClearSound: return "Dźwięk z pada " + std::to_string(u.drumSel + 1) + ": " + padName(u.drumSel);
        default: return "WSZYSTKO: nowy, pusty beat";
    }
}

void clearChosen(int i) {
    Ui& u = *s_ui;
    switch (clearRow(i)) {
        case kClearTrack: cmd(CmdType::ClearTrack, (uint8_t)trackOf(u.tab)); break;
        case kClearSeq:
            for (uint8_t t = 0; t < kTracks; ++t) cmd(CmdType::ClearTrack, t);
            break;
        case kClearSound: s_worker->loadPad((uint8_t)u.drumSel, "", false); break;
        default: u.confirm = Confirm::NewBeat; return;
    }
    toast("wyczyszczono");
}

const std::vector<ListEntry>* pickList() {
    switch (s_ui->picker) {
        case Picker::Kit: return &s_ui->view.kits;
        case Picker::Bass: return &s_ui->view.basses;
        case Picker::Pitch: return &s_ui->view.pitches;
        case Picker::Sample:
        case Picker::PadFile: return &s_ui->view.samples;
        case Picker::Beat: return &s_ui->view.beats;
        default: return nullptr;
    }
}

bool isKitFile(const ListEntry& e) { return e.path.size() > 5 && e.path.compare(e.path.size() - 5, 5, ".json") == 0; }

/* A pad takes a WAV, not a Slicer kit; those stand first in the list. */
int pickFirst() {
    int n = 0;
    if (s_ui->picker == Picker::PadFile)
        for (const auto& e : s_ui->view.samples) n += isKitFile(e);
    return n;
}

int pickCount() {
    if (s_ui->picker == Picker::Menu) return kSettingRows;
    if (s_ui->picker == Picker::Clear) return s_ui->tab == kTabDrums ? 4 : 3;
    const auto* l = pickList();
    return l ? (int)l->size() - pickFirst() : 0;
}

std::string pickText(int i) {
    if (s_ui->picker == Picker::Menu) return settingText(i);
    if (s_ui->picker == Picker::Clear) return clearText(i);
    return (*pickList())[(size_t)(i + pickFirst())].name;
}

bool overlayOpen() { return s_ui->picker != Picker::None || s_ui->confirm != Confirm::None; }

void openPicker(Picker p) {
    Ui& u = *s_ui;
    u.picker = p;
    u.edit = false;
    u.pickSel = 0;
    if (p == Picker::Kit) u.pickSel = std::max(0, u.view.kit);
    if (p == Picker::Bass) u.pickSel = std::max(0, u.view.bass);
    if (p == Picker::Pitch) u.pickSel = std::max(0, u.view.pitch);
    u.pickAt = 0;
    u.heard.clear();
}

void closeOverlay() {
    Ui& u = *s_ui;
    if (s_settingEdit) {
        s_settingEdit = false;
        saveDeviceSettings();
    }
    if (!u.heard.empty() && tools()) tools()->stopPreview();
    u.heard.clear();
    u.picker = Picker::None;
    u.confirm = Confirm::None;
}

void pickChosen(int i) {
    Ui& u = *s_ui;
    if (i < 0 || i >= pickCount()) return;
    if (u.picker == Picker::Menu) { settingChosen(i); return; }
    if (u.picker == Picker::Clear) {
        closeOverlay();
        clearChosen(i);
        return;
    }
    const Picker p = u.picker;
    const ListEntry e = (*pickList())[(size_t)(i + pickFirst())];
    closeOverlay();
    switch (p) {
        case Picker::Kit:
            for (auto& m : u.meta.pads) m = PadMix{};   // a kit comes with its own balance
            applyLevels();
            s_worker->loadKit(i);
            break;
        case Picker::Bass: s_worker->loadInstrument(kBass, i); break;
        case Picker::Pitch: s_worker->loadInstrument(kPitch, i); break;
        case Picker::PadFile: s_worker->loadPad((uint8_t)u.drumSel, e.path, false); break;
        case Picker::Sample:
            s_worker->loadSample(e.path);
            u.sliceSel = 0;
            if (u.tab == kTabRec) setTab(kTabSample);
            break;
        case Picker::Beat:
            u.openNext = e.path;
            saveThen(After::Open);
            break;
        default: break;
    }
}

void confirmYes() {
    const Confirm c = s_ui->confirm;
    closeOverlay();
    if (c == Confirm::NewBeat) saveThen(After::NewBeat);
    else if (c == Confirm::Leave) saveThen(After::Leave);
}

void movePick(int d) {
    Ui& u = *s_ui;
    const int n = pickCount();
    if (!n) return;
    u.pickSel = ((u.pickSel + d) % n + n) % n;   // round the end: the last is one step back
    u.pickAt = nowMs();
}

/// A file the list rests on is heard, before it is loaded.
void hearPick() {
    Ui& u = *s_ui;
    if (!u.pickAt || nowMs() - u.pickAt < 250 || (u.picker != Picker::Sample && u.picker != Picker::PadFile)) return;
    u.pickAt = 0;
    const ListEntry& e = (*pickList())[(size_t)(u.pickSel + pickFirst())];
    if (isKitFile(e) || !tools() || u.st.playing) return;
    if (tools()->preview(e.path, 0, 0, false)) u.heard = e.path;
}

/* ── The encoder's way over the screen ─────────────────────────────────── */

int itemCount() {
    const Ui& u = *s_ui;
    switch (u.tab) {
        case kTabDrums: return 4;
        case kTabSample: return sliceCount() ? 1 : 0;
        case kTabSeq: return kSeqs;
        case kTabMix: return u.page == kPageTracks ? kTracks * 3 : u.page == kPageMaster ? (int)kMasterKnobs : 16;
        default: return 0;
    }
}

/// Everything that can be chosen now, as it is read: top to bottom, left to right.
std::vector<Ref> objects() {
    std::vector<Ref> o = {{Obj::Play, 0}, {Obj::Bpm, 0}, {Obj::Sequence, 0}, {Obj::Menu, 0}, {Obj::Name, 0}, {Obj::Chip, 0}};
    for (int i = 0; i < itemCount(); ++i) o.push_back({Obj::Item, (uint8_t)i});
    for (uint8_t i = 0; i < keyCount(s_ui->tab); ++i) o.push_back({Obj::Key, i});
    for (uint8_t i = 0; i < kTabCount; ++i) o.push_back({Obj::Tab, i});
    return o;
}

void moveFocus(int d) {
    const std::vector<Ref> o = objects();
    int at = 0;
    for (int i = 0; i < (int)o.size(); ++i)
        if (o[(size_t)i] == s_ui->focus) at = i;
    const int n = (int)o.size();
    s_ui->focus = o[(size_t)(((at + d) % n + n) % n)];
    if (s_ui->focus.o == Obj::Item && s_ui->tab == kTabMix) {
        if (s_ui->page == kPagePads) s_ui->drumSel = padOfCell(s_ui->focus.i);
        if (s_ui->page == kPageTracks) s_ui->trackSel = s_ui->focus.i / 3;
    }
}

void encoderTurn(int d) {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) return;
    if (u.picker != Picker::None) {
        if (u.picker == Picker::Menu && s_settingEdit) settingTurn(u.pickSel, d);
        else movePick(d);
        return;
    }
    if (!u.edit) { moveFocus(d); return; }
    const Value v = valueOf(u.focus);
    if (v.ok()) setValue(u.focus, v.v + d * v.step);
    else u.edit = false;
}

void encoderClick() {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) confirmYes();
    else if (u.picker != Picker::None) pickChosen(u.pickSel);
    else if (u.edit) u.edit = false;
    else if (valueOf(u.focus).ok()) u.edit = true;
    else act(u.focus);
}

void encoderHold() {
    if (overlayOpen()) return;
    s_ui->edit = false;
    cmd(s_ui->st.playing ? CmdType::Stop : CmdType::Play);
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

/* Power: the list, a value, a mode, a take, the transport -- one step back
 * each; with nothing left, the question of going back to the full firmware. */
bool onPowerBack(void*) {
    Ui& u = *s_ui;
    if (overlayOpen()) closeOverlay();
    else if (u.edit) u.edit = false;
    else if (u.copyArmed) {
        u.copyArmed = false;
        applyPads();
    } else if (u.handCut) {
        u.hand.count = 0;        // as it was
        startHandCut();
    } else if (u.recIn == RecIn::Recording) stopTake();
    else if (s_player->master().fx()) s_player->master().releaseFx();
    else if (u.st.playing) cmd(CmdType::Stop);
    else u.confirm = Confirm::Leave;
    return true;
}

/// A pad, on the screen's side: what the tab does with it beside playing.
void padOnScreen(const PadEv& ev) {
    Ui& u = *s_ui;
    const uint8_t pad = ev.pad;
    if (!ev.vel) {
        if (u.recIn == RecIn::Recording && u.recPad == pad) {
            if (nowMs() - u.recStart < kTapMs) {      // a tap: the pad as it is
                u.recDrop = true;
                s_engine->pushHit(Hit{kDrums, pad, 110});
            }
            stopTake();
        }
        return;
    }
    u.flashAt[pad] = nowMs();
    if (u.handCut) {
        if (ev.whole <= 0 || u.hand.count >= Slices::kMax) return;
        if ((uint32_t)ev.whole > u.hand.start[u.hand.count - 1] + 512) u.hand.start[u.hand.count++] = (uint32_t)ev.whole;
        u.sliceSel = u.hand.count - 1;
        return;
    }
    switch (u.tab) {
        case kTabDrums: u.drumSel = pad; break;
        case kTabRec: startTake(pad); break;
        case kTabBass:
        case kTabPitch: u.noteSel[noteIndex()] = pad; break;
        case kTabSample:
            if (pad < sliceCount()) u.sliceSel = pad;
            break;
        case kTabSeq:
            if (pad < 8) chooseSeq(pad);
            else if (pad < 8 + kTracks) cmd(CmdType::Mute, (uint8_t)(pad - 8), u.st.mute[pad - 8] ? 0 : 1);
            else if (pad == 12) cmd(CmdType::NewSeq);
            else if (pad == 13) nextBars();
            else if (pad == 14) {
                cmd(CmdType::ChainClear);
                toast("łańcuch wyczyszczony");
            } else tapKey(3);
            break;
        case kTabMix:
            if (u.page == kPagePads) {
                u.drumSel = pad;
                if (!u.edit || u.focus.o == Obj::Item) u.focus = {Obj::Item, (uint8_t)cellOfPad(pad)};
            } else if (u.page != kPageFx) {
                if (pad < kTracks) cmd(CmdType::Mute, pad, u.st.mute[pad] ? 0 : 1);
                else if (pad < 4 + kTracks) cmd(CmdType::Solo, (uint8_t)(pad - 4), u.st.solo[pad - 4] ? 0 : 1);
            }
            break;
        default: break;
    }
}

/* ── Drawing: the content ──────────────────────────────────────────────── */

struct Lane {
    uint8_t track, id;
    std::string name;
    uint32_t color;
};
Lane s_lanes[4];

uint16_t steps() { return (uint16_t)(s_seq->bars * 16); }

void chooseLanes() {
    /* The pad last played first, then the two pads this sequence plays most
     * (else the kick, the snare, the hat), in pad order; the sample last. */
    uint16_t count[16] = {};
    const EventList& d = s_seq->tracks[kDrums];
    for (uint16_t i = 0; i < d.count; ++i) if (d.ev[i].id < 16) ++count[d.ev[i].id];
    uint8_t pick[3] = {(uint8_t)s_ui->drumSel, 0, 0};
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
    for (int k = 0; k < 3; ++k) s_lanes[k] = Lane{kDrums, pick[k], padName(pick[k]), kDrumColor[pick[k]]};
    s_lanes[3] = Lane{kSample, 0, "SLICER", C_SAMPLE};
}

/// A lane touched or clicked: its pad is the one chosen, and it is heard.
void hearLane(int i) {
    const Lane& l = s_lanes[i];
    if (l.track == kDrums) s_ui->drumSel = l.id;
    s_engine->pushHit(Hit{l.track, l.track == kDrums ? l.id : (uint8_t)s_ui->sliceSel, 110});
}

void drawLanes(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const uint16_t n = steps();
    constexpr int32_t kLaneH = 25, kNameW = 64;
    const int32_t cw = (kW - kNameW) / n;
    for (int k = 0; k < 4; ++k) {
        const Lane& ln = s_lanes[k];
        const int32_t y = y0 + k * kLaneH;
        const bool sel = ln.track == kDrums && ln.id == u.drumSel;
        if (sel) rect(l, 0, y, kNameW - 3, y + kLaneH - 2, ln.color);
        write(l, 5, y, kNameW - 10, kLaneH - 1, ln.name, sel ? C_DARK : ln.color, kSmall);
        bool hit[64] = {};
        const EventList& list = s_seq->tracks[ln.track];
        for (uint16_t i = 0; i < list.count; ++i)
            if (ln.track == kSample || list.ev[i].id == ln.id) hit[std::min<int>(list.ev[i].tick / (kPpq / 4), n - 1)] = true;
        for (uint16_t s = 0; s < n; ++s) {
            const int32_t x = kNameW + s * cw;
            const bool head = u.st.playing && s == u.step % n;
            rect(l, x, y, x + cw - 2, y + kLaneH - 2, hit[s] ? ln.color : head ? 0x4A4E54 : (s / 4) % 2 ? 0x121416 : 0x1E2124);
            if (hit[s] && head) rect(l, x, y, x + cw - 2, y + 3, 0xFFFFFF);
        }
    }
}

void drawRec(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const bool on = u.recIn == RecIn::Recording;
    const int32_t wide = (int32_t)(u.peak * (kW - 12));
    rect(l, 6, y0 + 4, kW - 7, y0 + 29, 0x1A1C1F);
    rect(l, 6, y0 + 4, 5 + wide, y0 + 29, u.peak > 0.95f ? C_REC : on ? C_SAMPLE : C_PLAY);
    char b[64];
    if (on && u.recPad >= 0) std::snprintf(b, sizeof b, "NAGRYWA NA PAD %d: %.1f s", u.recPad + 1, (double)(nowMs() - u.recStart) / 1000.0);
    else if (on) std::snprintf(b, sizeof b, "NAGRYWA DO SLICERA: %.1f s", (double)(nowMs() - u.recStart) / 1000.0);
    else std::snprintf(b, sizeof b, "%s", u.recIn == RecIn::Waiting ? "zapisuję nagranie..." : "GOTOWY");
    write(l, 6, y0 + 34, kW - 12, 22, b, on ? C_REC : C_TEXT);
    write(l, 6, y0 + 58, kW - 12, 18, "TRZYMAJ PAD: nagrywa na ten pad, puść = gotowe", C_ACCENT, kSmall);
    write(l, 6, y0 + 76, kW - 12, 18, "NAGRAJ: dłuższy sampel, pocięty do SLICERA", C_MUTED, kSmall);
}

void drawWave(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const Worker::View& v = u.view;
    if (!v.hasSample || !v.sampleFrames) {
        write(l, 0, y0, kW, kContentH, "nagraj w REC albo dotknij nazwy i wybierz plik", C_MUTED, kSmall, LV_TEXT_ALIGN_CENTER);
        return;
    }
    const Slices& s = u.handCut ? u.hand : v.slices;
    constexpr int32_t kNumH = 14;
    const int32_t top = y0 + kNumH, h = kContentH - kNumH - 2, mid = top + h / 2;
    auto xOf = [&](uint32_t f) { return (int32_t)((uint64_t)f * kW / v.sampleFrames); };
    const int sel = u.sliceSel;
    if (sel < s.count) rect(l, xOf(s.start[sel]), top, xOf(s.endOf(sel)) - 1, top + h, 0x3A1F1A);
    const int cols = (int)sizeof v.wave;
    for (int i = 0; i < cols; ++i) {
        const uint32_t f = (uint32_t)((uint64_t)v.sampleFrames * i / cols);
        const bool in = sel < s.count && f >= s.start[sel] && f < s.endOf(sel);
        const int32_t bh = 2 + v.wave[i] * (h - 6) / 100, x = i * kW / cols;
        rect(l, x, mid - bh / 2, x + 1, mid + bh / 2, in ? C_SAMPLE : 0x8A8F95);
    }
    for (int i = 0; i < s.count; ++i) {
        const int32_t x = xOf(s.start[i]);
        if (i) rect(l, x, y0 + 2, x, top + h, i == sel ? C_SAMPLE : 0x50555B);
        if (xOf(s.endOf(i)) - x > 12) write(l, x + 3, y0, 18, kNumH, std::to_string(i + 1), i == sel ? C_SAMPLE : C_MUTED, kSmall);
    }
    const int32_t at = s_player->sampler().wholeAt();
    if (u.handCut && at >= 0) rect(l, xOf((uint32_t)at), top, xOf((uint32_t)at) + 1, top + h, C_ACCENT);
}

void drawRoll(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const Scale scale = u.meta.scale;
    const uint8_t steps0 = scaleSteps(scale), rows = steps0 + 1;   // the scale and its octave
    const int32_t rh = kContentH / rows;
    const uint16_t n = steps();
    constexpr int32_t kNameW = 32;
    const int32_t cw = (kW - kNameW) / n;
    const uint32_t color = kTrackColor[noteTrack()];
    const int f = u.noteSel[noteIndex()], frow = f == steps0 ? steps0 : f % steps0;
    for (uint8_t r = 0; r < rows; ++r) {
        const uint8_t deg = rows - 1 - r;   // the top row is the highest
        const int32_t y = y0 + r * rh;
        const bool root = scaleIsRoot(scale, deg);
        if (deg == frow) rect(l, 0, y, kNameW - 3, y + rh - 2, color);
        write(l, 3, y, kNameW - 5, rh - 1, noteName(scaleNote(scale, noteRoot(), deg)), deg == frow ? C_DARK : root ? color : C_MUTED, kSmall);
        for (uint16_t s = 0; s < n; ++s) {
            const int32_t x = kNameW + s * cw;
            const bool head = u.st.playing && s == u.step % n;
            rect(l, x, y, x + cw - 2, y + rh - 2, head ? 0x4A4E54 : root ? 0x24262C : (s / 4) % 2 ? 0x121416 : 0x1A1C1F);
        }
    }
    const EventList& list = s_seq->tracks[noteTrack()];
    for (uint16_t i = 0; i < list.count; ++i) {
        const Event& ev = list.ev[i];
        // The row of the note's degree; a note an octave or more up is drawn white.
        int pad = -1;
        for (uint8_t p = 0; p < 16; ++p)
            if (scaleNote(scale, noteRoot(), p) == ev.id) { pad = p; break; }
        if (pad < 0) continue;
        const int32_t y = y0 + (rows - 1 - (pad == steps0 ? steps0 : pad % steps0)) * rh;
        const int32_t x1 = kNameW + (int32_t)ev.tick * cw * 4 / kPpq;
        const int32_t x2 = std::min<int32_t>(kW - 1, x1 + std::max<int32_t>(cw - 2, (int32_t)ev.len * cw * 4 / kPpq - 2));
        rect(l, x1, y, x2, y + rh - 2, pad > steps0 ? 0xFFFFFF : color);
    }
}

/// Where item @p i of the content stands, in the content's own pixels.
lv_area_t itemArea(int i) {
    const Ui& u = *s_ui;
    switch (u.tab) {
        case kTabDrums: return {0, i * 25, 61, i * 25 + 23};
        case kTabSample: return {0, 0, kW - 1, kContentH - 1};
        case kTabSeq: return {i % 4 * 80, i / 4 * 38, i % 4 * 80 + 78, i / 4 * 38 + 36};
        default: break;
    }
    if (u.page == kPageTracks) {
        const int32_t y = i / 3 * 25;
        if (i % 3 == 0) return {0, y, 239, y + 23};
        return {i % 3 == 1 ? 241 : 281, y, i % 3 == 1 ? 279 : 319, y + 23};
    }
    if (u.page == kPageMaster) return {i % 3 * 107, i / 3 * 51, i % 3 * 107 + 105, i / 3 * 51 + 49};
    return {i % 4 * 80, i / 4 * 25, i % 4 * 80 + 78, i / 4 * 25 + 23};
}

/// A value as a bar behind its name: from the left, or out from the middle.
void drawBar(lv_layer_t* l, const lv_area_t& a, const Value& v, uint32_t color) {
    rect(l, a.x1, a.y1, a.x2, a.y2, C_KEY);
    const int32_t span = a.x2 - a.x1;
    auto x = [&](int at) { return a.x1 + span * (at - v.lo) / (v.hi - v.lo); };
    if (v.lo < 0) {
        const int32_t zero = x(0), at = x(v.v);
        rect(l, std::min(zero, at), a.y1, std::max(zero, at) + 1, a.y2, color);
    } else if (v.v > v.lo) {
        rect(l, a.x1, a.y1, x(v.v), a.y2, color);
    }
}

void drawSeq(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    BeatEngine::SeqInfo info;
    for (int i = 0; i < kSeqs; ++i) {
        lv_area_t a = itemArea(i);
        s_engine->readSeqInfo(i, info);
        const bool play = i == u.st.current, queued = i == u.st.queued;
        const uint32_t fg = play ? C_DARK : info.used ? C_TEXT : C_LOW;
        rect(l, a.x1, y0 + a.y1, a.x2, y0 + a.y2, play ? C_SEQ : info.used ? 0x1C3039 : 0x101214);
        if (queued) frame(l, a.x1, y0 + a.y1, a.x2, y0 + a.y2, C_SEQ);
        write(l, a.x1 + 8, y0 + a.y1, 20, 36, std::string(1, (char)('A' + i)), fg, &lv_font_montserrat_16);
        if (info.used) write(l, a.x1 + 26, y0 + a.y1, 50, 36, info.name[0] ? info.name : std::to_string(info.bars) + "T", fg, kSmall, LV_TEXT_ALIGN_RIGHT);
    }
    ChainStep steps[kChainMax];
    const uint8_t len = s_engine->readChain(steps);
    std::string t = len ? "" : "łańcuch pusty: + ŁAŃCUCH dodaje bieżącą sekwencję";
    for (uint8_t i = 0; i < len; ++i) {
        const bool cur = u.st.chainOn && i == u.st.chainPos;
        t += std::string(cur ? "[" : "") + (char)('A' + steps[i].seq) + "x" + std::to_string(steps[i].repeats) + (cur ? "]" : "") + "  ";
    }
    write(l, 6, y0 + 78, kW - 12, 22, t, u.st.chainOn ? C_SEQ : C_MUTED, kSmall);
}

void drawMix(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    for (int i = 0; i < itemCount(); ++i) {
        lv_area_t a = itemArea(i);
        a.y1 += y0;
        a.y2 += y0;
        const int32_t aw = a.x2 - a.x1 + 1, ah = a.y2 - a.y1 + 1;
        const Value v = valueOf({Obj::Item, (uint8_t)i});
        if (u.page == kPageTracks) {
            const int t = i / 3;
            if (i % 3) {
                const bool on = i % 3 == 1 ? u.st.mute[t] : u.st.solo[t];
                rect(l, a.x1, a.y1, a.x2, a.y2, on ? (i % 3 == 1 ? C_REC : C_ACCENT) : C_KEY);
                write(l, a.x1, a.y1, aw, ah, i % 3 == 1 ? "M" : "S", on ? C_DARK : C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
                continue;
            }
            drawBar(l, a, v, dim(kTrackColor[t], u.st.mute[t] ? 6 : 2));
            write(l, a.x1 + 8, a.y1, 110, ah, std::string(kTrackName[t]) + (u.st.frozen[t] ? " *" : ""), C_TEXT);
            char b[16];
            if (v.v) std::snprintf(b, sizeof b, "%.0f dB", 20.0 * std::log10(v.v / 100.0));
            write(l, a.x1 + 140, a.y1, aw - 148, ah, v.v ? b : "cisza", C_TEXT, kSmall, LV_TEXT_ALIGN_RIGHT);
        } else if (u.page == kPagePads) {
            const int p = padOfCell(i);
            const bool sel = p == u.drumSel;
            drawBar(l, a, v, dim(kDrumColor[p], sel ? 1 : 3));
            const uint32_t fg = sel && v.v - v.lo > (v.hi - v.lo) * 2 / 5 ? C_DARK : C_TEXT;   // on the bar, or beside it
            write(l, a.x1 + 4, a.y1, 50, ah, padName(p), fg, kSmall);
            write(l, a.x1 + 52, a.y1, aw - 56, ah, (v.lo < 0 && v.v > 0 ? "+" : "") + std::to_string(v.v), C_TEXT, kSmall, LV_TEXT_ALIGN_RIGHT);
        } else if (u.page == kPageMaster) {
            Value c = v;
            const bool middle = i >= kLow;    // 50 is nothing: shown as 0, out from the middle
            if (middle) c = {v.v - 50, -50, 50, 1};
            drawBar(l, a, c, u.meta.master.on ? (i == kPress ? 0x7F9206 : dim(C_MIX, 2)) : 0x34383D);
            write(l, a.x1 + 6, a.y1 + 4, aw - 12, 18, kKnobLabel[i], u.meta.master.on ? C_TEXT : C_MUTED, kSmall);
            write(l, a.x1 + 6, a.y1 + 22, aw - 12, 24, (middle && c.v > 0 ? "+" : "") + std::to_string(c.v), C_TEXT, &lv_font_montserrat_16);
        } else {
            const int fx = padOfCell(i);
            const bool on = s_player->master().fx() & (1u << fx);
            const uint32_t c = kFxColor[fx / 4];
            rect(l, a.x1, a.y1, a.x2, a.y2, on ? c : dim(c, 5));
            write(l, a.x1, a.y1, aw, ah, kFxLabel[fx], on ? C_DARK : C_TEXT, kSmall, LV_TEXT_ALIGN_CENTER);
        }
    }
}

void drawContent(lv_event_t* e) {
    lv_layer_t* l = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(lv_event_get_target_obj(e), &c);
    const Ui& u = *s_ui;
    switch (u.tab) {
        case kTabDrums: drawLanes(l, c.y1); break;
        case kTabRec: drawRec(l, c.y1); break;
        case kTabSample: drawWave(l, c.y1); break;
        case kTabBass:
        case kTabPitch: drawRoll(l, c.y1); break;
        case kTabSeq: drawSeq(l, c.y1); break;
        default: drawMix(l, c.y1); break;
    }
    if (u.focus.o == Obj::Item && u.focus.i < itemCount()) {
        const lv_area_t a = itemArea(u.focus.i);
        frame(l, a.x1, c.y1 + a.y1, a.x2, c.y1 + a.y2, u.edit ? C_ACCENT : 0xFFFFFF);
        if (u.edit) frame(l, a.x1 + 2, c.y1 + a.y1 + 2, a.x2 - 2, c.y1 + a.y2 - 2, C_ACCENT);
    }
    if (!u.toast.empty()) {
        rect(l, 0, c.y2 - 23, kW - 1, c.y2, C_ACCENT);
        write(l, 8, c.y2 - 23, kW - 16, 24, u.toast, C_DARK, textW(u.toast, kFont) > kW - 16 ? kSmall : kFont);
    }
}

/// Moves when the content would be drawn differently.
uint32_t contentKey() {
    const Ui& u = *s_ui;
    Hash h;
    h.add((uint32_t)u.tab << 8 | u.page);
    h.add(u.toast);
    h.add((uint32_t)u.focus.o << 16 | (uint32_t)u.focus.i << 8 | u.edit);
    h.add(u.st.playing ? u.step : 0xFFFF);
    h.add(u.st.edits);
    h.add((uint32_t)u.st.current << 8 | u.st.bars);
    h.add(u.view.padsRev);
    switch (u.tab) {
        case kTabDrums: h.add((uint32_t)u.drumSel); break;
        case kTabRec:
            h.add((uint32_t)(u.peak * 80.0f));
            h.add((uint32_t)u.recIn);
            h.add(u.recIn == RecIn::Recording ? (nowMs() - u.recStart) / 100 : 0);
            break;
        case kTabSample:
            h.add((uint32_t)u.sliceSel);
            h.add(u.view.sampleFrames);
            h.add(u.view.sampleName);
            for (int i = 0; i < u.view.slices.count; ++i) h.add(u.view.slices.start[i]);
            if (u.handCut) h.add((uint32_t)s_player->sampler().wholeAt() / 2000);
            h.add(u.handCut ? u.hand.count : 0xFF);
            break;
        case kTabBass:
        case kTabPitch: h.add((uint32_t)u.noteSel[noteIndex()] << 16 | (uint32_t)u.meta.scale << 8 | noteRoot()); break;
        case kTabSeq: h.add((uint32_t)(u.st.queued + 1) << 16 | (uint32_t)u.st.chainPos << 8 | u.st.chainOn); break;
        default:
            for (int i = 0; i < itemCount(); ++i) h.add((uint32_t)valueOf({Obj::Item, (uint8_t)i}).v);
            for (int t = 0; t < kTracks; ++t) h.add(u.st.mute[t] | u.st.solo[t] << 1 | (u.st.frozen[t] != nullptr) << 2);
            h.add((uint32_t)u.drumSel << 8 | u.padParam);
            h.add((uint32_t)s_player->master().fx() << 1 | u.meta.master.on);
            break;
    }
    return h.k;
}

/* ── Drawing: the bars ─────────────────────────────────────────────────── */

std::string headName() {
    const Ui& u = *s_ui;
    const Worker::View& v = u.view;
    auto at = [](const std::vector<ListEntry>& l, int i) { return i >= 0 && i < (int)l.size() ? l[(size_t)i].name : std::string("..."); };
    switch (u.tab) {
        case kTabDrums: return at(v.kits, v.kit) + (v.ownPads ? " +" : "");
        case kTabRec: return "RECORDER";
        case kTabSample: return v.hasSample ? v.sampleName : "WYBIERZ PLIK";
        case kTabBass: return at(v.basses, v.bass);
        case kTabPitch: return at(v.pitches, v.pitch);
        case kTabMix:
            if (u.page == kPagePads) return "PAD " + std::to_string(u.drumSel + 1) + ": " + padName(u.drumSel);
            if (u.page == kPageMaster) return "MASTERING";
            if (u.page == kPageFx) return "TRZYMAJ PAD";
            [[fallthrough]];
        default: return u.meta.name + (!u.adoptAt && saveKey() != u.savedKey ? " *" : "");
    }
}

std::string chipText() {
    const Ui& u = *s_ui;
    switch (u.tab) {
        case kTabDrums: return "SWING " + std::to_string(u.st.swing);
        case kTabRec: return recSrcName(u.recSrc);
        case kTabSample: return sliceCount() ? "CIĘCIE " + std::to_string(u.sliceSel + 1) : "";
        case kTabBass:
        case kTabPitch: return std::string("TON ") + kNoteName[u.meta.root % 12];
        case kTabSeq: return "TAKTY " + std::to_string(u.st.bars);
        default:
            if (u.page == kPageTracks) return u.st.frozen[u.trackSel] ? "ODMROŹ" : "ZAMROŹ";
            if (u.page == kPagePads) return kPadParamLabel[u.padParam];
            if (u.page == kPageMaster) return u.meta.master.on ? "WŁĄCZONY" : "WYŁĄCZONY";
            return "MOC " + std::to_string(u.fxAmount);
    }
}

void fillZones(std::vector<Cell> (&z)[kZones]) {
    const Ui& u = *s_ui;
    const uint32_t acc = kTabAccent[u.tab];
    auto cell = [](int x, int cw, std::string t, Ref r, uint32_t back = C_KEY, uint32_t fg = C_TEXT, bool small = false, bool left = false) {
        Cell c;
        c.x = (int16_t)x;
        c.w = (int16_t)cw;
        c.text = std::move(t);
        c.bg = back;
        c.fg = fg;
        c.ref = r;
        c.small = small;
        c.left = left;
        return c;
    };
    const bool rec = u.st.rec >= 0;
    z[kZTop].push_back(cell(0, 72, u.st.playing ? LV_SYMBOL_STOP " STOP" : LV_SYMBOL_PLAY " PLAY", {Obj::Play, 0},
                            rec ? C_REC : u.st.playing ? C_PLAY : C_KEY, rec || u.st.playing ? C_DARK : C_TEXT));
    z[kZTop].push_back(cell(73, 78, std::to_string((int)std::lround(u.st.bpm)) + " BPM", {Obj::Bpm, 0}));
    const int bar = u.st.tick / kTicksBar + 1;
    z[kZTop].push_back(cell(152, 86, std::string("SEKW ") + (char)('A' + u.st.current) + " " + std::to_string(u.st.playing ? bar : u.st.bars) +
                                         (u.st.playing ? "/" + std::to_string(u.st.bars) : "T"), {Obj::Sequence, 0}, C_KEY, C_SEQ));
    z[kZTop].push_back(cell(239, 81, LV_SYMBOL_LIST " MENU", {Obj::Menu, 0}));
    z[kZHead].push_back(cell(0, 212, headName(), {Obj::Name, 0}, C_BG, acc, false, true));
    z[kZHead].push_back(cell(213, 107, chipText(), {Obj::Chip, 0}));
    const int keys = keyCount(u.tab);
    for (uint8_t i = 0; i < keys; ++i) {
        uint32_t back = C_KEY, fg = C_TEXT;
        const bool recKey = i == 0 && u.tab <= kTabPitch;
        if (recKey) {
            const bool on = u.tab == kTabRec ? u.recIn == RecIn::Recording : u.st.rec == trackOf(u.tab);
            back = on ? C_REC : 0x4A1512;
            fg = on ? C_DARK : 0xFFB3AD;
        }
        if ((u.tab == kTabMix && i == u.page) || (u.tab == kTabSeq && ((i == 1 && u.copyArmed) || (i == 3 && u.st.chainOn))) ||
            (u.tab == kTabSample && i == 3 && u.handCut)) {
            back = acc;
            fg = C_DARK;
        }
        z[kZKeys].push_back(cell(i * kW / keys, (i + 1) * kW / keys - i * kW / keys - 1, keyLabel(i), {Obj::Key, i}, back, fg));
    }
    for (uint8_t i = 0; i < kTabCount; ++i) {
        const int x = i * kW / kTabCount;
        const bool on = i == u.tab;
        z[kZTabs].push_back(cell(x, (i + 1) * kW / kTabCount - x - 1, kTabLabel[i], {Obj::Tab, i}, on ? kTabAccent[i] : 0x0E1012, on ? C_DARK : C_MUTED, true));
    }
}

void drawZone(lv_event_t* e) {
    const Zone& z = *static_cast<const Zone*>(lv_event_get_user_data(e));
    lv_layer_t* l = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(lv_event_get_target_obj(e), &c);
    const int32_t h = c.y2 - c.y1;            // the last line is the gap to the next zone
    for (const Cell& x : z.cells) {
        const int32_t x2 = x.x + x.w - 1;
        const bool focus = x.ref == s_ui->focus, edit = focus && s_ui->edit;
        rect(l, x.x, c.y1, x2, c.y1 + h - 1, edit ? C_ACCENT : x.bg);
        const lv_font_t* f = x.small || textW(x.text, kFont) > x.w - 8 ? kSmall : kFont;
        if (x.left) f = &lv_font_montserrat_16;
        const size_t nl = x.text.find('\n');
        if (nl != std::string::npos) {
            const uint32_t fg = edit ? C_DARK : x.fg;
            write(l, x.x + 1, c.y1 + 5, x.w - 2, 13, x.text.substr(0, nl), fg, kSmall, LV_TEXT_ALIGN_CENTER);
            write(l, x.x + 1, c.y1 + h - 19, x.w - 2, 13, x.text.substr(nl + 1), fg, kSmall, LV_TEXT_ALIGN_CENTER);
        } else
        write(l, x.x + (x.left ? 6 : 2), c.y1, x.w - (x.left ? 10 : 4), h, x.text, edit ? C_DARK : x.fg, f,
              x.left ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER);
        if (focus) frame(l, x.x, c.y1, x2, c.y1 + h - 1, edit ? C_DARK : 0xFFFFFF);
    }
}

/* ── Drawing: a list or a question, over the whole screen ─────────────── */

constexpr int kRows = 6;
constexpr int32_t kRowH = 29, kListY = 28, kFootY = 202;

int firstRow() { return std::clamp(s_ui->pickSel - 2, 0, std::max(0, pickCount() - kRows)); }

void drawOverlay(lv_event_t* e) {
    lv_layer_t* l = lv_event_get_layer(e);
    const Ui& u = *s_ui;
    rect(l, 0, 0, kW - 1, 239, C_BG);
    auto foot = [&](int n, int i, const char* t, uint32_t back = C_KEY, uint32_t fg = C_TEXT) {
        const int32_t fw = kW / n;
        rect(l, i * fw, kFootY, i * fw + fw - 2, 239, back);
        write(l, i * fw + 2, kFootY, fw - 6, 38, t, fg, kFont, LV_TEXT_ALIGN_CENTER);
    };
    if (u.confirm != Confirm::None) {
        const bool fresh = u.confirm == Confirm::NewBeat;
        write(l, 0, 40, kW, 30, fresh ? "NOWY BEAT?" : "WYJŚĆ Z BEAT FLOW?", C_TEXT, &lv_font_montserrat_16, LV_TEXT_ALIGN_CENTER);
        write(l, 0, 84, kW, 24, "Obecny beat zostaje na karcie.", C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
        write(l, 0, 108, kW, 24, fresh ? "Kit i instrumenty zostają." : "Wrócisz do pełnego firmware'u.", C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
        foot(2, 0, "NIE");
        foot(2, 1, "TAK", C_ACCENT, C_DARK);
        return;
    }
    static const char* const kTitle[] = {"", "KIT", "808 I BASY", "PITCH PLAY", "SLICER: KITY I NAGRANIA", "DŹWIĘK NA PAD", "BEATY", "MENU", "CLEAR"};
    const int n = pickCount(), first = firstRow();
    write(l, 8, 0, 230, 28, kTitle[(int)u.picker], C_ACCENT, &lv_font_montserrat_16);
    if (n) write(l, 240, 0, 72, 28, std::to_string(u.pickSel + 1) + " / " + std::to_string(n), C_MUTED, kSmall, LV_TEXT_ALIGN_RIGHT);
    else write(l, 0, 90, kW, 30, "nic tu nie ma na karcie", C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
    for (int r = 0; r < kRows && first + r < n; ++r) {
        const bool sel = first + r == u.pickSel;
        const int32_t y = kListY + r * kRowH;
        rect(l, 0, y, kW - 1, y + kRowH - 2, sel ? C_ACCENT : 0x101214);
        write(l, 8, y, kW - 16, kRowH - 1, pickText(first + r), sel ? C_DARK : C_TEXT);
    }
    foot(4, 0, LV_SYMBOL_UP);
    foot(4, 1, LV_SYMBOL_DOWN);
    foot(4, 2, "ZAMKNIJ");
    foot(4, 3, u.picker == Picker::Menu ? "OK" : u.picker == Picker::Clear ? "CZYŚĆ" : "WCZYTAJ", C_ACCENT, C_DARK);
}

uint32_t overlayKey() {
    const Ui& u = *s_ui;
    Hash h;
    h.add((uint32_t)u.picker << 8 | (uint32_t)u.confirm);
    h.add((uint32_t)u.pickSel);
    h.add(u.view.listsRev);
    if (u.picker == Picker::Menu)
        for (int i = 0; i < kSettingRows; ++i) h.add(settingText(i));
    return h.k;
}

void touchOverlay(int32_t x, int32_t y) {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) {
        if (y >= kFootY) {
            if (x >= kW / 2) confirmYes();
            else closeOverlay();
        }
        return;
    }
    if (y >= kFootY) {
        const int i = x / 80;
        if (u.picker == Picker::Menu && s_settingEdit && i < 2) settingTurn(u.pickSel, i ? -1 : 1);
        else if (i < 2) movePick(i ? kRows : -kRows);
        else if (i == 2) closeOverlay();
        else pickChosen(u.pickSel);
        return;
    }
    if (y < kListY) return;
    const int i = firstRow() + (y - kListY) / kRowH;
    if (i >= pickCount()) return;
    if (i == u.pickSel) pickChosen(i);   // a second touch takes it, as in the kit browser
    else {
        s_settingEdit = false;
        u.pickSel = i;
        u.pickAt = nowMs();
        if (u.picker == Picker::Menu) pickChosen(i);
    }
}

/* ── Touch ─────────────────────────────────────────────────────────────── */

bool inside(const lv_area_t& a, int32_t x, int32_t y) { return x >= a.x1 && x <= a.x2 + 1 && y >= a.y1 && y <= a.y2 + 1; }

/// A finger lands on @p r: a value is taken hold of, anything else acts at once.
void touch(Ref r, int32_t x) {
    Ui& u = *s_ui;
    const bool same = u.focus == r;
    if (!same) u.edit = false;
    u.focus = r;
    const Value v = valueOf(r);
    if (v.ok()) {
        u.drag = r;
        u.dragging = true;
        u.dragX = x;
        u.dragFrom = v.v;
        if (r.o != Obj::Item) u.edit = same ? !u.edit : true;   // then the encoder has it
        return;
    }
    act(r);
}

void onTouch(lv_event_t* e) {
    Ui& u = *s_ui;
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (code == LV_EVENT_PRESSED) {
        u.dragging = false;
        if (overlayOpen()) { touchOverlay(p.x, p.y); return; }
        if (p.y >= kContentY && p.y < kContentY + kContentH) {
            const int32_t y = p.y - kContentY;
            if (u.tab == kTabSample && sliceCount() && !u.handCut) {   // the slice under the finger, heard
                const uint32_t f = (uint32_t)((uint64_t)u.view.sampleFrames * p.x / kW);
                for (int i = 0; i < sliceCount(); ++i)
                    if (f >= u.view.slices.start[i] && f < u.view.slices.endOf(i)) u.sliceSel = i;
                u.focus = {Obj::Item, 0};
                s_engine->pushHit(Hit{kSample, (uint8_t)u.sliceSel, 110});
                return;
            }
            for (int i = 0; i < itemCount(); ++i) {
                lv_area_t a = itemArea(i);
                if (u.tab == kTabDrums) a.x2 = kW - 1;
                if (!inside(a, p.x, y)) continue;
                const Ref r{Obj::Item, (uint8_t)i};
                if (u.tab == kTabMix && u.page == kPageFx) {
                    u.focus = r;
                    u.touchFx = padOfCell(i);
                    s_player->master().holdFx((uint8_t)u.touchFx, true);
                    return;
                }
                if (u.tab == kTabMix && u.page == kPagePads) {
                    u.drumSel = padOfCell(i);
                    s_engine->pushHit(Hit{kDrums, (uint8_t)u.drumSel, 110});
                }
                touch(r, p.x);
                return;
            }
            return;
        }
        for (int z = 0; z < kZones; ++z) {
            lv_area_t a;
            lv_obj_get_coords(s_zone[z].obj, &a);
            if (p.y < a.y1 || p.y > a.y2) continue;
            for (const Cell& c : s_zone[z].cells) {
                if (p.x < c.x || p.x > c.x + c.w) continue;
                const Ref r = c.ref;   // acting may rebuild the cells
                touch(r, p.x);
                return;
            }
        }
        return;
    }
    if (code == LV_EVENT_PRESSING && u.dragging) {
        const int32_t dx = p.x - u.dragX;
        const Value v = valueOf(u.drag);
        if (std::abs(dx) < 6 || !v.ok() || (v.lo == -1 && v.hi == 1)) return;
        const int32_t span = u.drag.o == Obj::Item && u.page == kPageTracks ? 240 : 160;
        setValue(u.drag, u.dragFrom + (int)(dx * (v.hi - v.lo) / span));
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        u.dragging = false;
        if (u.touchFx >= 0) s_player->master().holdFx((uint8_t)u.touchFx, false);
        u.touchFx = -1;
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
            if (!blink) want[u.drumSel] = kDrumColor[u.drumSel];
            break;
        case kTabRec:
            for (int p = 0; p < 16; ++p) want[p] = u.view.ownPads & (1u << p) ? dim(C_REC, 2) : dim(C_REC, 8);
            if (u.recIn == RecIn::Recording && u.recPad >= 0) want[u.recPad] = blink ? 0xFFFFFF : C_REC;
            break;
        case kTabSample: {
            const int n = u.handCut ? u.hand.count : sliceCount();
            for (int p = 0; p < n; ++p)
                want[p] = now - hitAt[1][p] < kFlashMs || p == u.sliceSel ? C_SAMPLE : dim(C_SAMPLE, 5);
            break;
        }
        case kTabBass:
        case kTabPitch: {
            const uint32_t c = kTrackColor[noteTrack()];
            for (uint8_t p = 0; p < 16; ++p) want[p] = scaleIsRoot(u.meta.scale, p) ? c : dim(c, 4);
            want[u.noteSel[noteIndex()]] = blink ? 0xFFFFFF : c;
            break;
        }
        default:
            if (u.page == kPageFx) {
                const uint16_t on = s_player->master().fx();
                for (int p = 0; p < 16; ++p) want[p] = on & (1u << p) ? kFxColor[p / 4] : dim(kFxColor[p / 4], 5);
            } else if (u.page == kPagePads) {
                for (int p = 0; p < 16; ++p) want[p] = now - hitAt[0][p] < kFlashMs ? kDrumColor[p] : dim(kDrumColor[p], 4);
                want[u.drumSel] = blink ? 0xFFFFFF : kDrumColor[u.drumSel];
            } else {
                for (uint8_t t = 0; t < kTracks; ++t) {
                    want[t] = u.st.mute[t] ? 0x500000 : kTrackColor[t];
                    want[4 + t] = u.st.solo[t] ? kTrackColor[t] : dim(kTrackColor[t], 6);
                }
            }
            break;
    }
    if (u.copyArmed) {
        for (auto& c : want) c = blink ? c : 0x300000;
    }
    for (int p = 0; p < 16; ++p)
        if (u.flashAt[p] && now - u.flashAt[p] < kFlashMs) want[p] = 0xFFFFFF;
    crosspad::PadManager& pm = crosspad::getPadManager();
    for (uint8_t i = 0; i < 16; ++i) {
        if (!u.ledsStale && want[i] == u.leds[i]) continue;
        u.leds[i] = want[i];
        pm.setPadColor(i, crosspad::RgbColor((want[i] >> 16) & 0xFF, (want[i] >> 8) & 0xFF, want[i] & 0xFF));
    }
    u.ledsStale = false;
}

/* ── Tabs, the tick ───────────────────────────────────────────────────── */

void setTab(Tab t) {
    Ui& u = *s_ui;
    if (t >= kTabCount) return;
    if (u.recIn != RecIn::Off && t != kTabRec) {
        toast("najpierw zatrzymaj nagranie");
        return;
    }
    if (t == u.tab) {
        u.focus = {Obj::Key, 0};
        return;
    }
    if (u.handCut) startHandCut();
    // The input is held only while REC is on screen, the effects only while theirs is.
    if (u.tab == kTabRec && tools()) tools()->releaseInput();
    u.tab = t;
    u.edit = false;
    u.copyArmed = false;
    u.focus = {Obj::Key, (uint8_t)(t == kTabMix ? u.page : 0)};
    u.ledsStale = true;
    applyPads();
    if (t == kTabRec) {
        u.peak = 0;
        applyInput();
    }
}

/// Every zone whose picture has changed, and nothing else.
void paint() {
    std::vector<Cell> next[kZones];
    fillZones(next);
    for (int z = 0; z < kZones; ++z) {
        Hash h;
        for (const Cell& c : next[z]) {
            h.add(c.text);
            h.add(c.bg);
            h.add(c.fg);
            h.add(c.ref == s_ui->focus ? 1 + s_ui->edit : 0);
        }
        s_zone[z].cells.swap(next[z]);
        if (h.k == s_zone[z].key) continue;
        s_zone[z].key = h.k;
        lv_obj_invalidate(s_zone[z].obj);
    }
    if (s_ui->tab == kTabDrums) chooseLanes();
    const uint32_t k = contentKey();
    if (k != s_contentKey) {
        s_contentKey = k;
        lv_obj_invalidate(s_content);
    }
    const bool open = overlayOpen();
    if (open == lv_obj_has_flag(s_overlay, LV_OBJ_FLAG_HIDDEN)) {
        if (open) lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    if (!open) return;
    const uint32_t o = overlayKey();
    if (o != s_overlayKey) {
        s_overlayKey = o;
        lv_obj_invalidate(s_overlay);
    }
}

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
    for (int i = 0; i < n; ++i) padOnScreen(evs[i]);

    // The worker.
    const uint32_t openedBefore = u.view.openedRev, msgBefore = u.view.messageRev;
    const bool listsBefore = u.view.listsReady;
    if (s_worker->view(u.view.rev, u.view)) {
        if (u.view.openedRev != openedBefore && u.view.opened) {
            Cmd c;
            c.type = CmdType::Load;
            c.ptr = u.view.opened;   // the worker keeps it until the next beat is opened
            s_engine->pushCmd(c);
            u.meta = u.view.openedMeta;
            applyKey();
            applyLevels();
            u.sliceSel = 0;
            u.adoptAt = now + 500;
        }
        // The first lists: a name no beat has, until a beat is opened over it.
        if (!listsBefore && u.view.listsReady && !u.view.openedRev) freshName();
        if (u.view.messageRev != msgBefore && !u.view.message.empty()) toast(u.view.message.c_str());
    }
    if (!u.view.busy.empty()) {
        u.toast = u.view.busy + (u.view.progress ? "... " + std::to_string(u.view.progress) + "%" : "...");
        u.toastUntil = now + 300;
    }
    if (u.toastUntil && (int32_t)(now - u.toastUntil) >= 0) {
        u.toastUntil = 0;
        u.toast.clear();
    }
    if (u.sliceSel >= std::max(1, sliceCount()) && !u.handCut) u.sliceSel = 0;

    // REC.
    if (crosspad::ISampleTools* t = tools()) {
        if (u.tab == kTabRec) {
            float l = 0, r = 0;
            t->peaks(l, r);
            u.peak = std::min(1.0f, std::max({l, r, u.peak * 0.85f}));
        }
        if (u.recIn == RecIn::Recording && now - u.recStart > kMaxRecMs) stopTake();
        if (u.recIn == RecIn::Waiting) {
            const crosspad::RecStatus rs = t->recStatus();
            if (!rs.recording) takeDone(rs);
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
    // The sample played out: what was cut is what there is.
    if (u.handCut && now - u.handAt > 300 && s_player->sampler().wholeAt() < 0) startHandCut();
    autosave();
    if (u.picker != Picker::None) hearPick();

    // Freezes: a new one to the engine; one it let go of back to the worker.
    if (u.view.frozenRev != frozenRevSeen && u.view.frozen) {
        frozenRevSeen = u.view.frozenRev;
        const FrozenAudio* f = u.view.frozen;
        const uint8_t t = f->track;
        if (u.frozenRetired[t]) s_worker->releaseFrozen(u.frozenRetired[t]);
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
            s_worker->releaseFrozen(u.frozenRetired[t]);
            u.frozenRetired[t] = nullptr;
        }
        if (u.frozenHeld[t] && u.frozenSeen[t] && u.st.frozen[t] != u.frozenHeld[t]) {
            s_worker->releaseFrozen(u.frozenHeld[t]);   // thawed: an edit, a load, ODMROŹ
            u.frozenHeld[t] = nullptr;
            u.frozenSeen[t] = false;
        }
    }

    if (u.focus.o == Obj::Item && u.focus.i >= itemCount()) u.focus = {Obj::Key, 0};
    paint();
    drawLeds();
}

/* ── Build and teardown ───────────────────────────────────────────────── */

lv_obj_t* zone(lv_obj_t* parent, int32_t y, int32_t h, lv_event_cb_t draw, void* data) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_PRESS_LOCK);   // a finger that slides keeps what it holds
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, 0, y);
    lv_obj_set_size(o, kW, h);
    lv_obj_add_event_cb(o, draw, LV_EVENT_DRAW_MAIN, data);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(o, onTouch, c, nullptr);
    return o;
}

lv_obj_t* lv_CreateBeatFlow(lv_obj_t* parent, App*) {
    if (!s_padLock) s_padLock = xSemaphoreCreateMutex();
    if (!s_ui) s_ui = new Ui();
    if (!s_seq) s_seq = new Seq();
    if (!s_engine) {
        s_engine = new BeatEngine();
        s_player = new BeatPlayer(*s_engine);
        if (!s_player->master().enableFx()) std::printf("[BeatFlow] no memory for the stutters and echoes\n");
        s_node = new BeatNode();
        crosspad::getAudioModule().addNode(s_node);
        s_worker = new Worker();
        s_worker->start(*s_player);
    }
    Ui& u = *s_ui;
    u.meta.name = u.meta.name.empty() ? "BEAT 01" : u.meta.name;
    applyKey();
    applyLevels();
    s_player->master().setAmount(u.fxAmount);
    s_engine->readSeq(0, *s_seq);

    s_screen = lv_obj_create(parent);
    lv_obj_remove_style_all(s_screen);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_screen, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    s_zone[kZTop].obj = zone(s_screen, 0, kTopH, drawZone, &s_zone[kZTop]);
    s_zone[kZHead].obj = zone(s_screen, kTopH, kHeadH, drawZone, &s_zone[kZHead]);
    s_content = zone(s_screen, kContentY, kContentH, drawContent, nullptr);
    s_zone[kZKeys].obj = zone(s_screen, kContentY + kContentH, kKeysH, drawZone, &s_zone[kZKeys]);
    s_zone[kZTabs].obj = zone(s_screen, 240 - kTabsH, kTabsH, drawZone, &s_zone[kZTabs]);
    s_overlay = zone(s_screen, 0, 240, drawOverlay, nullptr);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);

    // The encoder: one object, always editing, so a turn is a key here.
    s_input = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_input);
    lv_obj_set_size(s_input, 1, 1);
    lv_obj_add_flag(s_input, LV_OBJ_FLAG_SCROLLABLE);
    s_group = lv_group_create();
    lv_group_add_obj(s_group, s_input);
    lv_obj_add_event_cb(s_input, onEncoderKey, static_cast<lv_event_code_t>(LV_EVENT_KEY | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_add_event_cb(s_input, onEncoderLong, LV_EVENT_LONG_PRESSED, nullptr);
    if (lv_indev_t* nav = crosspad_gui::getGuiPlatform().getNavigationEncoder()) {
        s_prevGroup = lv_indev_get_group(nav);
        lv_indev_set_group(nav, s_group);
    }
    lv_group_focus_obj(s_input);
    lv_group_set_editing(s_group, true);

    s_backToken = crosspad_gui::ui_back_push(onPowerBack, nullptr);

    if (!s_padLogic) {
        s_padLogic = std::make_shared<BeatPadLogic>();
        crosspad::getPadManager().registerPadLogic(kPadLogicName, s_padLogic);
    }
    u.ledsStale = true;
    applyPads();
    s_timer = lv_timer_create(tick, kTickMs, nullptr);   // draws the first picture too, on LVGL's own stack
    std::printf("[BeatFlow] ready\n");
    return s_screen;
}

void lv_DestroyBeatFlow(lv_obj_t* root) {
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = nullptr;
    }
    if (s_engine) cmd(CmdType::Stop);
    if (s_player) s_player->master().releaseFx();
    if (s_ui->tab == kTabRec && tools()) tools()->releaseInput();
    s_ui->tab = kTabDrums;
    s_ui->focus = Ref{};
    crosspad_gui::ui_back_remove(s_backToken);
    s_backToken = 0;
    if (lv_indev_t* nav = crosspad_gui::getGuiPlatform().getNavigationEncoder()) lv_indev_restore_group(nav, s_prevGroup);
    if (s_group) {
        lv_group_delete(s_group);
        s_group = nullptr;
    }
    for (Zone& z : s_zone) z = Zone{};
    s_screen = s_input = s_content = s_overlay = nullptr;
    s_contentKey = s_overlayKey = 0;
    if (root) lv_obj_delete_async(root);
}

} // namespace

REGISTER_APP_PL(BeatFlow, nullptr, crosspad_gui::resolveAppIcon("beatflow.png"), lv_CreateBeatFlow, lv_DestroyBeatFlow,
                nullptr, nullptr, nullptr, 0, kPadLogicName)

#endif // USE_LVGL
