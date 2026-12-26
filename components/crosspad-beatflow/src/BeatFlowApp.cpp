// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file BeatFlowApp.cpp
 * @brief Beat Flow: a beat in a few minutes on one loop, from the sounds the
 *        studio's apps make. The one app of the beatflow firmware kit.
 *
 * The screen is CrossPad Studio's: its transport bar with the keys in the same
 * places (tempo, position, menu, REC, UNDO in DUB's, PLAY, metronome, load and
 * battery), then what the tab plays with, its content, the keys, seven tabs. The
 * tiles have air between them, what a finger reaches has not: the zones touch
 * edge to edge. A touch acts the moment it lands.
 *
 * The encoder walks over everything on the screen in reading order (objects());
 * a click does what a touch does; on a value it opens it -- turn, click to
 * leave. A hold is PLAY / STOP on every tab, the power button one step back.
 * A tab opens with the encoder on its first key: REC where there is one.
 *
 * The sequencer runs inside the audio node (BeatEngine, sample-exact), every
 * sound plays by Studio's engines (StudioSampler), the card is the worker's
 * (BeatFlowWorker). This file is the screen, the pads, the encoder and the
 * LEDs, on an lv_timer on the LVGL thread. A tile is drawn again only when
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
#include <crosspad/audio/IInputGain.hpp>
#include <crosspad/settings/IKeyValueStore.hpp>
#include <crosspad/pad/IPadLogicHandler.hpp>
#include <crosspad/pad/PadManager.hpp>
#include <crosspad/platform/IClock.hpp>
#include <crosspad/platform/IFileSystem.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/sampletools/ISampleTools.hpp>
#include <crosspad/pad/PadLedController.hpp>
#include <crosspad/settings/CrosspadSettings.hpp>
#include <crosspad/settings/ISettingsUI.hpp>
#include <crosspad/status/CrosspadStatus.hpp>
#include <crosspad/stm32/reg_map.h>

#include "crosspad-gui/components/app_icon.h"
#include "crosspad-gui/components/power_gesture.h"
#include "crosspad-gui/fw/IFwViewService.h"
#include "crosspad-gui/platform/GuiServices.h"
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

/* ── Palette: Studio's (crosspad-gui transport_bar.cpp, the kit browser) ── */
constexpr uint32_t C_BG = 0x16181B, C_KEY = 0x20242A, C_LINE = 0x2C3138, C_TEXT = 0xE8EAED, C_MUTED = 0x8D949D;
constexpr uint32_t C_LOW = 0x5C6268, C_DARK = 0x06120C, C_ACCENT = 0xC6FF47, C_REC = 0xFF5C5C, C_MINT = 0x00FF88, C_AMBER = 0xFFC857;
constexpr uint32_t C_DRUMS = 0xFFC857, C_SNARE = 0x5AB4FF, C_HAT = 0xA5F04A, C_PERC = 0xA77BF0, C_FX = 0x4FE0B0;
constexpr uint32_t C_SAMPLE = 0xFF8A3D, C_BASS = 0xF06FD0, C_PITCH = 0xA77BF0, C_SEQ = 0x5AB4FF, C_MIX = 0x4FE0B0;

enum Tab : uint8_t { kTabDrums = 0, kTabRec, kTabSample, kTabBass, kTabPitch, kTabSeq, kTabMix, kTabCount };
constexpr uint32_t kTabAccent[kTabCount] = {C_DRUMS, C_REC, C_SAMPLE, C_BASS, C_PITCH, C_SEQ, C_MIX};
constexpr const char* kTabLabel[kTabCount] = {"DRUMS", "REC", "SLICER", "808", "PITCH", "SEQ", "MIX"};
/// MIX's five pages, its keys.
enum Page : uint8_t { kPageTracks = 0, kPageEq, kPagePads, kPageMaster, kPageFx, kPageCount };
constexpr const char* kPageLabel[kPageCount] = {"TRACKS", "EQ", "PADS", "MASTER", "EFFECTS"};
constexpr const char* kEqLabel[kEqBands] = {"LOW", "MID", "HIGH"};
enum PadParam : uint8_t { kPadLevel = 0, kPadPan, kPadTune, kPadParams };
constexpr const char* kPadParamLabel[kPadParams] = {"LEVEL", "PAN", "TUNE"};
constexpr const char* kKnobLabel[kMasterKnobs] = {"PRESS", "DIRT", "LOW", "HIGH", "WIDTH", "LOUD"};
constexpr const char* kFxLabel[kMasterFxCount] = {"LOWPASS", "HIGHPASS", "PHONE", "CRUSH", "STUT 1/4", "STUT 1/8",
                                                  "STUT 1/16", "STUT 1/32", "TAPE STOP", "REVERSE", "GATE 1/8",
                                                  "GATE 1/16", "ECHO", "DUB", "PUMP", "SILENCE"};
constexpr uint32_t kFxColor[4] = {C_SEQ, C_HAT, C_SAMPLE, C_PERC};   // a row of pads each
constexpr uint32_t kTrackColor[kTracks] = {C_DRUMS, C_SAMPLE, C_BASS, C_PITCH};
constexpr const char* kTrackName[kTracks] = {"DRUMS", "SLICER", "808", "PITCH"};
/// The track a tab's pads play; -1 where they do something else.
constexpr int trackOf(uint8_t tab) {
    return tab == kTabDrums ? kDrums : tab == kTabSample ? kSample : tab == kTabBass ? kBass : tab == kTabPitch ? kPitch : -1;
}
constexpr uint32_t kAutosaveMs = 2000;      // stopped and untouched this long: the beat is saved
constexpr uint32_t kHoldMs = 500;           // the metronome's key held: its options
constexpr uint32_t kTapMs = 200;            // REC: a pad let go sooner only plays

constexpr const char* kDrumLabel[16] = {"KICK",  "SNARE", "CLAP",  "RIM",   "KICK 2", "SNARE 2", "HAT",   "OPEN HAT",
                                        "KICK 3", "GHOST", "HAT 2", "PERC", "TOM L",  "TOM H",   "CRASH", "FX"};
constexpr uint32_t kDrumColor[16] = {C_DRUMS, C_SNARE, C_SNARE, C_SNARE, C_DRUMS, C_SNARE, C_HAT, C_HAT,
                                     C_DRUMS, C_SNARE, C_HAT,   C_PERC,  C_PERC,  C_PERC,  C_FX,  C_FX};
constexpr const char* kSeqNames[] = {"", "INTRO", "VERSE", "CHORUS", "BRIDGE", "BREAK", "DROP", "OUTRO"};
constexpr const char* kScaleName[] = {"MINOR", "MAJOR", "DORIAN", "PENTA\nMINOR"};
constexpr const char* kNoteName[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
constexpr const char* kQuantName[] = {"Q OFF", "Q 1/8", "Q 1/16", "Q 1/16T"};
/// Note repeat: what a held pad plays, and the ticks between.
constexpr const char* kRepeatName[] = {"REP OFF", "REP 1/4", "REP 1/8", "REP 1/8T", "REP 1/16", "REP 1/16T", "REP 1/32", "REP 1/32T"};
constexpr uint8_t kRepeatTicks[] = {0, kPpq, kPpq / 2, kPpq / 3, kPpq / 4, kPpq / 6, kPpq / 8, kPpq / 12};
constexpr int kRepeats = (int)sizeof kRepeatTicks;
constexpr const char* kChopName[] = {"CHOP\n16", "CHOP\n8", "CHOP\nAUTO", "CHOP\nHAND"};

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
std::atomic<bool> s_padsRepeat{true};      // note repeat is for the pads where REP is on screen
std::atomic<uint8_t> s_scale{0}, s_root{36}, s_pitchRoot{60};
std::atomic<uint16_t> s_heldNote[16];      // kHeld | the track << 8 | the pad, slice or note a held pad plays
constexpr uint16_t kHeld = 0x8000;
std::atomic<uint16_t> s_heldFx{0};         // the effects held by pads, not by the screen
SemaphoreHandle_t s_padLock = nullptr;     // the pads' producers: STM task, HIL verbs

struct PadEv {
    uint8_t pad;
    uint8_t vel;       // 0: release
    int32_t whole;     // where the sample was, played whole (CHOP BY HAND); -1 not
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
            s_heldNote[pad].store((uint16_t)(kHeld | does << 8 | note));
            s_engine->pushHit(Hit{(uint8_t)does, note, vel, s_padsRepeat.load()});
        } else if (does >= 0) {
            s_heldNote[pad].store((uint16_t)(kHeld | does << 8 | pad));
            s_engine->pushHit(Hit{(uint8_t)does, pad, vel, s_padsRepeat.load()});
        }
        pushPadEv(pad, vel);
        xSemaphoreGive(s_padLock);
    }
    void onPadRelease(crosspad::PadManager&, uint8_t pad) override {
        if (pad >= 16 || !s_engine) return;
        xSemaphoreTake(s_padLock, portMAX_DELAY);
        const uint16_t held = s_heldNote[pad].exchange(0);
        if (held) s_engine->pushHit(Hit{(uint8_t)(held >> 8 & 0x7F), (uint8_t)held, 0});
        if (s_heldFx.fetch_and((uint16_t)~(1u << pad)) & (1u << pad)) s_player->master().holdFx(pad, false);
        pushPadEv(pad, 0);
        xSemaphoreGive(s_padLock);
    }
    void onPadPressure(crosspad::PadManager&, uint8_t, uint8_t) override {}
};
std::shared_ptr<BeatPadLogic> s_padLogic;

/* ── Screen state (LVGL thread) ───────────────────────────────────────── */

enum class RecIn : uint8_t { Off, Recording, Waiting };
enum class Picker : uint8_t { None, Kit, Bass, Pitch, Sample, Browse, Beat, Menu, Clear, Metro };
enum class Confirm : uint8_t { None, NewBeat, Leave };
/// What waits for the beat to be on the card.
enum class After : uint8_t { None, NewBeat, Open, Leave };

/// Something the encoder can stand on and a finger can touch.
enum class Obj : uint8_t { Bpm, Sequence, Menu, Rec, Undo, Play, Metro, Name, Chip, Repeat, Item, Key, Tab };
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
    uint8_t repeat = 0, repeatLast = 4;   // note repeat: kRepeatTicks; what a touch turns on again
    // STEPS: the encoder walks the steps of the chosen pad and its click sets them.
    bool steps = false;
    int cursor = 0;
    uint8_t heldSeq = 0;         // the sequence EDIT and FX were opened on: a chain goes on under them
    // EDIT: the chosen pad's sound or slice, as the Sampler's pad editor has it.
    bool padEdit = false, fine = false;   // fine: START and END by the millisecond
    bool waveDrag = false;                // the finger holds one of them on the picture
    uint16_t editMask[kSeqs] = {}, sliceMask[kSeqs] = {};   // pads and slices changed and not told the worker yet
    uint32_t editAt = 0, delAt = 0;
    uint32_t padRevSeen[kPads] = {}, cutsRevSeen = 0;
    int askedPad = -1;                    // whose picture was asked for, in which sequence, and of which sound
    uint8_t askedSeq = 0;
    uint32_t askedRev = 0;
    // SLICER's FX: the knobs as they stand; the sample has them from APPLY on.
    bool toneEdit = false, toneWas = false;   // toneWas: the original is heard
    bool toneHear = false;                // the slice is played once it is ready
    Tone tone;
    bool toneAll = false;                 // the knobs are every slice's, not the chosen one's
    int toneOf = 0;                       // the slice they stand for
    SliceTones toneNew;                   // slices turned and left for another: APPLY takes them along
    uint32_t toneAt = 0, trialSeen = 0, sampleRevSeen = 0;
    uint8_t stepVel = 100, stepLen = 1;   // of the next one set; its length in steps (808, PITCH)
    BeatMeta meta;
    // REC: a take to SLICER or PITCH (recPad -1), or to the pad held down.
    RecIn recIn = RecIn::Off;
    int recPad = -1;
    bool recPitch = false;             // RECORD makes PITCH's instrument, not SLICER's sample
    bool recDrop = false;        // let go at once: the pad was only played
    crosspad::RecInput recSrc = crosspad::RecInput::Line;
    bool micClean = true;        // a take from the mics is cleaned before it is used
    uint32_t recStart = 0;
    float peak = 0;              // REC's meter, falling
    bool handCut = false;        // CHOP BY HAND: the sample plays, the pads cut it
    uint32_t handAt = 0;
    Slices hand;
    Picker picker = Picker::None;
    // Browse: the way down the card to the folder on screen, and the row left in each on the way.
    struct Folder { std::string path; int sel = 0; };
    std::vector<Folder> way = {{}};
    uint8_t browseFor = kDrums;  // the track it loads to; on DRUMS the pad chosen
    uint32_t browseSeen = 0;
    // The metronome, the board's own (not the beat's): saved in saveMetro().
    struct { bool on = true, always = false; uint8_t div = 1, countIn = 1, sound = 0, volume = 50; } metro;
    uint32_t metroHeld = 0;      // when a finger landed on its key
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
    bool dragging = false, dragMoved = false;
    uint32_t padHits = 0, repHits = 0;   // pads struck; as many when REP was touched
    bool repTouchedOn = false;           // ... and that touch turned it on
    int32_t dragX = 0, dragY = 0;
    int dragFrom = 0;
    int touchFx = -1;            // the effect the finger holds
    uint8_t recTrack = kDrums;   // what the bar's REC records where the tab has no track: the last one
    // The bar's readouts, twice a second.
    uint32_t meterAt = 0;
    int cpu = -1;                // %, -1: not measured here
    int voices = 0;
    // Beats handed to the engine: held until it has carried out as many Loads as were asked for.
    std::vector<std::shared_ptr<const BeatData>> loading;
    uint32_t loadsAsked = 0, loadingRev = 0;
    // Freezes handed to the engine: held until it lets go, then back to the worker.
    const FrozenAudio* frozenHeld[kTracks] = {};
    bool frozenSeen[kTracks] = {};
    const FrozenAudio* frozenRetired[kTracks] = {};
};
Ui* s_ui = nullptr;
Seq* s_seq = nullptr;            // the sequence on screen, a copy (PSRAM)

/* ── Zones ─────────────────────────────────────────────────────────────── */

constexpr int32_t kW = 320, kTopH = 40, kHeadH = 28, kKeysH = 36, kTabsH = 34;
constexpr int32_t kContentY = kTopH + kHeadH, kContentH = 240 - kTopH - kHeadH - kKeysH - kTabsH;   // 102

struct Cell {
    int16_t x = 0, w = 0;
    std::string text;
    uint32_t bg = C_KEY, fg = C_TEXT;
    Ref ref;
    bool small = false, left = false;
    bool on = false;             // the top bar: an ink tile, its sign in the bar's colour
};
struct Zone {
    lv_obj_t* obj = nullptr;
    std::vector<Cell> cells;
    std::vector<uint32_t> keys;  // what each cell showed when it was last drawn
    uint32_t key = 0;            // what is drawn beside them: the bar's colour, its readouts
};
enum : int { kZTop = 0, kZHead, kZKeys, kZTabs, kZones };
Zone s_zone[kZones];
lv_obj_t *s_screen = nullptr, *s_input = nullptr, *s_content = nullptr, *s_overlay = nullptr;
uint32_t s_contentKey = 0, s_overlayKey = 0, s_meterKey = 0;
int s_head = -1;                 // the playhead's column as drawn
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

/// Nothing of it is in what is being drawn: not even a task for LVGL to drop.
bool outside(const lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    const lv_area_t& c = layer->_clip_area;
    return x2 < c.x1 || x1 > c.x2 || y2 < c.y1 || y1 > c.y2;
}

void rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color, int32_t radius = 0) {
    if (x2 < x1 || y2 < y1 || outside(layer, x1, y1, x2, y2)) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

/// The encoder's ring, or an empty place: an outline, 2 px.
void frame(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color, int32_t radius = 0, int32_t width = 2) {
    if (outside(layer, x1, y1, x2, y2)) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = lv_color_hex(color);
    d.border_opa = LV_OPA_COVER;
    d.border_width = width;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

void line(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(color);
    d.width = 2;
    d.round_start = d.round_end = 1;
    d.p1 = {(lv_value_precise_t)x1, (lv_value_precise_t)y1};
    d.p2 = {(lv_value_precise_t)x2, (lv_value_precise_t)y2};
    lv_draw_line(layer, &d);
}

constexpr int32_t kRound = 6;    // a tile's corners
constexpr int32_t kLaneNameW = 64, kRollNameW = 32;   // the names left of the steps

/// @p c with @p over laid on it at @p opa of 255: Studio's washes, as a flat colour.
uint32_t mixed(uint32_t c, uint32_t over, uint32_t opa) {
    uint32_t r = 0;
    for (int s = 0; s <= 16; s += 8) r |= ((((c >> s) & 0xFF) * (255 - opa) + ((over >> s) & 0xFF) * opa) / 255) << s;
    return r;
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
    if (outside(layer, x, y, x + width - 1, y + h - 1)) return;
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

/// The preamp of what REC records, by IInputGain's numbers; -1 none (USB is digital).
int gainInput() {
    const crosspad::IInputGain* g = crosspad::getPlatformServices().inputGain;
    if (!g || s_ui->recSrc == crosspad::RecInput::Usb) return -1;
    return s_ui->recSrc == crosspad::RecInput::Line ? 1 : 0;
}

crosspad::ISampleTools* tools() { return crosspad::getPlatformServices().sampleTools; }

/// The mix as the beat has it: tracks, pads, master.
void applyLevels() {
    for (uint8_t t = 0; t < kTracks; ++t) s_player->setLevel(t, s_ui->meta.level[t] / 100.0f);
    for (uint8_t q = 0; q < kSeqs; ++q) {
        const SeqSound& snd = s_ui->meta.sound[q];
        for (uint8_t t = 0; t < kTracks; ++t)
            for (uint8_t b = 0; b < kEqBands; ++b) s_player->setEq(t, b, snd.eq[t][b], q);
        for (uint8_t p = 0; p < kPads; ++p) s_player->sampler().setPadMix(p, snd.pads[p], q);
    }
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

/// SEQ's keys past NEW and COPY.
enum SeqKey : int { kSeqDouble = 2, kSeqChainAdd, kSeqChain };

/// The keys of a tab: the pads' four tabs begin with REC and STEPS and end with CLEAR PAD and CLEAR ALL.
constexpr int kKeySteps = 1;
/// REC's own.
enum RecKey : int { kRecTake = 0, kRecInput, kRecGain, kRecClean, kRecSlicer, kRecPitch, kRecKeys };
/// DRUMS' own: a sound from the card for the chosen pad.
constexpr int kKeySample = 3, kKeyEdit = 4;   // EDIT stands there on SLICER too
/// PITCH's own: a take to play.
constexpr int kKeySound = 4;
/// SLICER's own.
constexpr int kKeyHand = 3, kKeyTone = 5;
/// EDIT's own keys, and the values over its picture.
enum EditKey : int { kEdDone = 0, kEdStart, kEdEnd, kEdReverse, kEdFull, kEdNorm, kEdDelete, kEdKeys };
enum EditValue : int { kEvVol = 0, kEvPan, kEvPitch, kEvHp, kEvLp, kEvChoke, kEditValues };
bool editing() { return s_ui->padEdit && (s_ui->tab == kTabDrums || s_ui->tab == kTabSample); }
/// FX' own keys.
enum ToneKey : int { kTnApply = 0, kTnScope, kTnPreset, kTnWas, kTnReset, kTnCancel, kTnKeys };
bool toning() { return s_ui->toneEdit && s_ui->tab == kTabSample; }
int keyCount(uint8_t tab) {
    if (editing()) return kEdKeys;
    if (toning()) return kTnKeys;
    return tab == kTabRec ? kRecKeys : tab == kTabSample ? 8 : tab == kTabDrums || tab == kTabPitch ? 7 : trackOf(tab) >= 0 ? 6 : 5;
}
/// The key at @p place from the left: CLEAR ALL, the last of the pads' tabs, stands first.
uint8_t keyAt(uint8_t tab, int place) {
    if (trackOf(tab) < 0 || editing() || toning()) return (uint8_t)place;
    return (uint8_t)(place ? place - 1 : keyCount(tab) - 1);
}

/* ── STEPS: the grid under the encoder ─────────────────────────────────── */

constexpr int kStepPage = 16;    // steps on screen while they are edited: a bar

uint16_t steps() { return (uint16_t)(s_seq->bars * 16); }
/// The steps on screen: all of them, or the bar the cursor is in.
int stepsFirst() { return s_ui->steps ? s_ui->cursor / kStepPage * kStepPage : 0; }
int stepsShown() { return s_ui->steps ? kStepPage : steps(); }

/// The pad chosen on this tab: the row.
int& rowSel() {
    Ui& u = *s_ui;
    return u.tab == kTabDrums ? u.drumSel : u.tab == kTabSample ? u.sliceSel : u.noteSel[noteIndex()];
}
/// ... and what it plays.
uint8_t rowId() {
    const uint8_t t = (uint8_t)trackOf(s_ui->tab);
    return isMelodic(t) ? noteForPad(t, (uint8_t)rowSel()) : (uint8_t)rowSel();
}

/// What the row plays on the cursor's step; nullptr nothing.
const Event* stepEvent() {
    const EventList& l = s_seq->tracks[trackOf(s_ui->tab)];
    for (uint16_t i = 0; i < l.count; ++i)
        if (l.ev[i].id == rowId() && l.ev[i].tick / kStepTicks == s_ui->cursor) return &l.ev[i];
    return nullptr;
}
int stepLenOf(const Event* e) { return e ? std::clamp((e->len + kStepTicks / 2) / kStepTicks, 1, kStepPage) : s_ui->stepLen; }

/// The cursor's step as it is to be; @p vel 0: off.
void setStep(uint8_t vel, int len) {
    Ui& u = *s_ui;
    Cmd c;
    c.type = CmdType::SetStep;
    c.a = (uint8_t)trackOf(u.tab);
    c.ev.tick = (uint16_t)(u.cursor * kStepTicks);
    c.ev.id = rowId();
    c.ev.vel = vel;
    c.ev.len = isMelodic(c.a) ? (uint16_t)(len * kStepTicks) : 0;
    if (!s_engine->pushCmd(c)) std::printf("[BeatFlow] command ring full\n");
}

void toggleStep() {
    Ui& u = *s_ui;
    const bool there = stepEvent() != nullptr;
    setStep(there ? 0 : u.stepVel, u.stepLen);
    const uint8_t t = (uint8_t)trackOf(u.tab);
    if (!there && !u.st.playing && !isMelodic(t)) s_engine->pushHit(Hit{t, rowId(), u.stepVel});
}

/// Past the row's end the next pad's begins.
void moveStep(int d) {
    Ui& u = *s_ui;
    const int n = steps(), rows = u.tab == kTabSample ? std::max(1, sliceCount()) : kPads;
    int at = u.cursor + d, row = rowSel();
    for (; at < 0; at += n) --row;
    for (; at >= n; at -= n) ++row;
    u.cursor = at;
    rowSel() = (row % rows + rows) % rows;
}

struct Value {
    int v = 0, lo = 0, hi = 0, step = 1;
    bool ok() const { return hi > lo; }
};

void startHandCut();
void applyPads();

/* ── What is a sequence's own ───────────────────────────────────────────── */

/// The one whose sound is on screen.
uint8_t seqOn() { return editing() || toning() ? s_ui->heldSeq : s_ui->st.current; }
char seqLetter() { return (char)('A' + seqOn()); }
SeqSound& snd() { return s_ui->meta.sound[seqOn()]; }
const Worker::View::Look& lookOn() { return s_ui->view.look[seqOn()]; }

/// @p to, made or copied over, sounds as @p from.
void takeSound(uint8_t from, uint8_t to) {
    Ui& u = *s_ui;
    u.meta.sound[to] = u.meta.sound[from];
    u.view.look[to] = u.view.look[from];
    u.editMask[to] = u.editMask[from];
    u.sliceMask[to] = u.sliceMask[from];
    applyLevels();
    s_worker->copySound(from, to);
}

void newSeq() {
    BeatEngine::SeqInfo info;
    for (uint8_t s = 0; s < kSeqs; ++s) {
        if (!s_engine->readSeqInfo(s, info) || info.used) continue;
        takeSound(s_ui->st.current, s);
        cmd(CmdType::NewSeq, s);
        return;
    }
    toast("A to H are all there: COPY over one");
}

/* ── EDIT: a pad's sound, a slice's ─────────────────────────────────────── */

uint8_t editTrack() { return s_ui->tab == kTabSample ? kSample : kDrums; }
PadEdit& editOf() { return editTrack() == kSample ? snd().slice[s_ui->sliceSel].edit : snd().edit[s_ui->drumSel]; }
PadMix& mixOf() { return editTrack() == kSample ? snd().slice[s_ui->sliceSel].mix : snd().pads[s_ui->drumSel]; }
uint32_t editColor() { return editTrack() == kSample ? C_SAMPLE : kDrumColor[s_ui->drumSel]; }
/// Moves when there is something else to look at.
uint32_t editRev() { return editTrack() == kSample ? s_ui->view.sliceRev : s_ui->view.padRev[s_ui->drumSel]; }
void hearEdit() { s_engine->pushHit(Hit{editTrack(), (uint8_t)rowSel(), 110}); }

/// The worker is told once it rests (tick()).
void tellEdit() {
    (editTrack() == kSample ? s_ui->sliceMask : s_ui->editMask)[seqOn()] |= (uint16_t)(1u << rowSel());
    s_ui->editAt = nowMs();
}

/// What is edited has been looked into: its length, how it comes.
bool editReady() {
    const auto& s = s_ui->view.padSound;
    return s.track == editTrack() && s.pad == rowSel() && s.seq == seqOn() && s.rev == editRev();
}
bool editCuts() { return editReady() && s_ui->view.padSound.frames > 0; }

/// It as it sounds, every field said.
PadEdit editNow() {
    PadEdit e = editOf();
    if (!editReady()) return e;
    const PadEdit& own = s_ui->view.padSound.own;
    if (!e.trim) e.start = own.start, e.end = own.end;
    if (!e.fx) e.hp = own.hp, e.lp = own.lp, e.reverse = own.reverse;
    if (e.choke < 0) e.choke = own.choke;
    return e;
}

enum : uint8_t { kSetTrim = 1, kSetFx = 2, kSetChoke = 4 };
/// @p to is its edit from now on; @p set: which of it was changed, the rest stays as it came.
void changeEdit(PadEdit to, uint8_t set) {
    PadEdit& e = editOf();
    if (!(set & kSetChoke)) to.choke = e.choke;
    to.trim = e.trim || (set & kSetTrim);
    to.fx = e.fx || (set & kSetFx);
    e = to;
    tellEdit();
}

int editMs(uint32_t frames) { return (int)((uint64_t)frames * 1000 / s_ui->view.padSound.rate); }
int editLenMs() { return editMs(s_ui->view.padSound.frames); }
int editEndMs(const PadEdit& e) { return e.end ? std::min(editMs(e.end), editLenMs()) : editLenMs(); }
constexpr int kLeastMs = 5;

/// A cutoff's place on the knob: 0 off, then the third-octave steps.
int cutoffStep(uint16_t hz) {
    for (int i = 0; hz && i < crosspad::kFxCutoffCount; ++i)
        if (crosspad::kFxCutoffs[i] >= hz) return i + 1;
    return 0;
}
std::string hzText(uint16_t hz) {
    if (!hz) return "OFF";
    if (hz < 1000) return std::to_string(hz);
    char b[16];
    std::snprintf(b, sizeof b, "%.*fk", hz % 1000 ? 1 : 0, hz / 1000.0);
    return b;
}

Value editValue(int i) {
    const PadMix& m = mixOf();
    if (i == kEvVol) return {m.level, 0, kPadLevelMax, 5};
    if (i == kEvPan) return {m.pan, -50, 50, 5};
    if (i == kEvPitch) return {m.semis, -12, 12, 1};
    const PadEdit e = editNow();
    if (i == kEvChoke) return editReady() ? Value{std::max<int>(0, e.choke), 0, 7, 1} : Value{};
    if (!editCuts()) return {};
    if (i == kEvHp) return {cutoffStep(e.hp), 0, crosspad::kFxCutoffCount, 1};
    const int lp = cutoffStep(e.lp);         // off is at the top, where it lets everything through
    return {lp ? lp - 1 : crosspad::kFxCutoffCount, 0, crosspad::kFxCutoffCount, 1};
}

void setEditValue(int i, int v) {
    PadEdit e = editNow();
    switch (i) {
        case kEvHp: e.hp = v ? crosspad::kFxCutoffs[v - 1] : 0; changeEdit(e, kSetFx); break;
        case kEvLp: e.lp = v < crosspad::kFxCutoffCount ? crosspad::kFxCutoffs[v] : 0; changeEdit(e, kSetFx); break;
        case kEvChoke: e.choke = (int8_t)v; changeEdit(e, kSetChoke); break;
        default: {
            PadMix& m = mixOf();
            if (i == kEvVol) m.level = (uint8_t)v;
            else if (i == kEvPan) m.pan = (int8_t)v;
            else m.semis = (int8_t)v;
            if (editTrack() == kSample) tellEdit();
            else applyLevels();
        }
    }
}

/// START or END, in milliseconds of the file.
Value trimValue(int key) {
    if (!editCuts()) return {};
    const PadEdit e = editNow();
    const int len = editLenMs(), step = s_ui->fine ? 1 : std::max(1, len / 200);
    if (len <= kLeastMs) return {};
    if (key == kEdStart) return {std::min(editMs(e.start), len - kLeastMs), 0, len - kLeastMs, step};
    return {editEndMs(e), kLeastMs, len, step};
}

void setTrim(int key, int ms) {
    PadEdit e = editNow();
    const uint32_t rate = s_ui->view.padSound.rate;
    if (key == kEdStart) e.start = (uint32_t)((uint64_t)std::min(ms, editEndMs(e) - kLeastMs) * rate / 1000);
    else {
        ms = std::max(ms, editMs(e.start) + kLeastMs);
        e.end = ms >= editLenMs() ? 0 : (uint32_t)((uint64_t)ms * rate / 1000);
    }
    changeEdit(e, kSetTrim);
}

void togglePadEdit() {
    Ui& u = *s_ui;
    if (!u.padEdit && u.tab == kTabSample && !sliceCount()) { toast("record or pick a file first"); return; }
    u.heldSeq = u.st.current;
    u.padEdit = !u.padEdit;
    u.steps = u.edit = u.fine = false;
    u.askedPad = -1;
    u.delAt = 0;
    u.focus = {Obj::Key, (uint8_t)(u.padEdit ? (int)kEdStart : kKeyEdit)};
}

void tapEditKey(int i) {
    Ui& u = *s_ui;
    if (i == kEdDone) { togglePadEdit(); return; }
    if (!editCuts()) { toast(editReady() ? "no sample on this pad: tap its name" : "reading the sample..."); return; }
    const bool slice = editTrack() == kSample;
    PadEdit e = editNow();
    switch (i) {
        case kEdReverse:
            e.reverse = !e.reverse;
            changeEdit(e, kSetFx);
            break;
        case kEdFull:
            e.start = e.end = 0;
            changeEdit(e, kSetTrim);
            toast(slice ? "the whole slice plays" : "the whole file plays");
            break;
        case kEdNorm:
            e.norm = !e.norm;
            changeEdit(e, 0);
            toast(e.norm ? "level up to -0.3 dB" : "level as it came");
            break;
        case kEdDelete:
            if (slice) {                 // its place in the sample is CHOP's; here it only comes back
                snd().slice[u.sliceSel] = SliceEdit{};
                tellEdit();
                toast("the slice as it was cut");
                break;
            }
            if (!u.delAt || nowMs() - u.delAt > 3000) {
                u.delAt = nowMs();
                toast("DEL again: takes the sound off the pad");
                return;
            }
            s_worker->loadPad((uint8_t)u.drumSel, "", false);
            toast("the pad is empty");
            break;
        default: break;
    }
    u.delAt = 0;
}

/* ── SLICER's FX: the sample's sound, rendered ─────────────────────────── */

struct TonePreset { const char* name; Tone tone; };
/// DRIVE, PUNCH, CRUSH, LOFI, LOW, HIGH, SPACE, PITCH, CHORUS, FLANGER, PHASER, TREMOLO.
constexpr TonePreset kTonePreset[] = {
    {"OFF",    {{0, 0, 0, 0, 0, 0, 0, 0}}},       {"TAPE",   {{35, -10, 0, 10, 3, -4, 0, 0}}},
    {"12 BIT", {{15, 20, 40, 45, 2, 0, 0, 0}}},   {"RADIO",  {{45, 0, 10, 35, -12, -3, 0, 0}}},
    {"DUB",    {{20, 0, 0, 15, 4, -6, 45, 0}}},   {"SLOWED", {{10, 0, 0, 10, 3, -3, 25, -5}}},
    {"HARD",   {{65, 60, 0, 0, 3, 3, 0, 0}}},     {"DUST",   {{20, -20, 25, 60, 2, -8, 10, 0}}},
    {"WIDE",   {{0, 0, 0, 0, 0, 2, 35, 0, 65}}},   {"JET",    {{15, 0, 0, 0, 0, 0, 15, 0, 0, 80}}},
    {"SWIRL",  {{10, 0, 0, 0, 2, 0, 25, 0, 0, 0, 85}}}, {"PULSE", {{0, 0, 0, 0, 0, 0, 30, 0, 25, 0, 0, 80}}},
    {"HALL",   {{0, 0, 0, 0, 0, 0, 85, 0}}},
};
constexpr int kTonePresets = (int)(sizeof kTonePreset / sizeof *kTonePreset);
constexpr const char* kToneLabel[kToneKnobs] = {"DRIVE", "PUNCH", "CRUSH", "LO-FI", "LOW", "HIGH", "SPACE", "PITCH",
                                                "CHORUS", "FLANGER", "PHASER", "TREMOLO"};
constexpr uint32_t kToneRestMs = 120;    // a knob let go this long: the slice is rendered to be heard

/// The preset the knobs stand at; -1 none.
int tonePreset() {
    for (int i = 0; i < kTonePresets; ++i)
        if (kTonePreset[i].tone == s_ui->tone) return i;
    return -1;
}

/// What slice @p s plays through, as far as it is applied.
const Tone& toneOf(int s) { return lookOn().sliceTones.of(s, lookOn().tone); }

/// The chosen slice's knobs, those of the one before put aside for APPLY.
void followTone() {
    Ui& u = *s_ui;
    if (u.toneAll || u.toneOf == u.sliceSel) return;
    u.toneNew.set(u.toneOf, u.tone, toneOf(u.toneOf));
    u.toneOf = u.sliceSel;
    u.tone = u.toneNew.of(u.toneOf, toneOf(u.toneOf));
}

/// Something sounds through FX, or would from APPLY on.
bool toneOn() {
    for (int s = 0; s < sliceCount(); ++s)
        if (toneOf(s).any()) return true;
    return false;
}

/// "3, 7": the slices of @p mask.
std::string sliceList(uint16_t mask) {
    std::string s;
    for (int i = 0; i < kPads; ++i)
        if (mask & (1u << i)) s += (s.empty() ? "" : ", ") + std::to_string(i + 1);
    return s;
}

/// What each slice sends into SPACE now in every sequence, the knobs of an open FX page included.
void sendSpace() {
    const Ui& u = *s_ui;
    const Tone now = u.toneWas ? Tone{} : u.tone;
    for (uint8_t q = 0; q < kSeqs; ++q) {
        const Worker::View::Look& l = u.view.look[q];
        const bool turned = toning() && q == u.heldSeq;
        uint8_t knob[BeatPlayer::kSends];
        for (int s = 0; s < BeatPlayer::kSends; ++s) {
            const Tone& kept = s < kPads ? l.sliceTones.of(s, l.tone) : l.tone;
            const Tone& t = !turned ? kept : u.toneAll || s == u.sliceSel ? now : s < kPads ? u.toneNew.of(s, kept) : kept;
            knob[s] = (uint8_t)t.v[kToneSpace];
        }
        s_player->setSpace(knob, q);
    }
}

/// The chosen slice through the knobs (or as it was recorded), as soon as it is rendered.
void hearTone() {
    Ui& u = *s_ui;
    followTone();
    const Tone want = u.toneWas ? Tone{} : u.tone;
    u.toneAt = 0;
    u.toneHear = false;
    if (u.view.trial.slice == u.sliceSel && u.view.trial.seq == u.heldSeq && u.view.trial.tone == want.rendered()) {
        s_engine->pushHit(Hit{kSample, (uint8_t)u.sliceSel, 110});
        return;
    }
    u.toneHear = true;
    s_worker->tryTone(u.heldSeq, want, (uint8_t)u.sliceSel);
}

void setTone(const Tone& t) {
    Ui& u = *s_ui;
    u.tone = t;
    u.toneWas = false;
    u.toneAt = nowMs();
}

void openTone() {
    Ui& u = *s_ui;
    if (!sliceCount()) { toast("record or pick a file first"); return; }
    if (!u.view.busy.empty()) return;            // said on the screen: an APPLY under way changes what the knobs start from
    if (u.handCut) startHandCut();
    u.heldSeq = u.st.current;
    u.toneEdit = true;
    u.steps = u.edit = u.padEdit = u.toneWas = u.toneHear = false;
    u.toneNew = SliceTones{};
    u.toneOf = u.sliceSel;
    u.tone = u.toneAll ? lookOn().tone : toneOf(u.sliceSel);
    u.toneAt = 0;
    u.trialSeen = u.view.trial.rev;
    u.focus = {Obj::Item, 0};
    applyPads();
    s_worker->tryTone(u.heldSeq, u.tone, (uint8_t)u.sliceSel);     // unheard: its sound is in memory by the first turn
    toast("turn a knob: the slice is heard   PAD: another");
}

/// @p apply: the slices turned have it from now on, or all of them; else they stay as they were.
void closeTone(bool apply) {
    Ui& u = *s_ui;
    if (!u.toneAll) u.toneNew.set(u.toneOf, u.tone, toneOf(u.toneOf));
    if (apply && u.toneAll) s_worker->setTone(u.heldSeq, u.tone);
    else if (apply && u.toneNew.own) s_worker->setSliceTones(u.heldSeq, u.toneNew.own, u.cutsRevSeen, u.toneNew.tone);
    else {
        s_worker->endTrial();
        if (apply) toast("nothing was turned");
    }
    u.toneNew = SliceTones{};
    u.toneEdit = u.edit = u.toneHear = false;
    u.toneAt = 0;
    u.focus = {Obj::Key, kKeyTone};
    applyPads();
}

void tapToneKey(int i) {
    Ui& u = *s_ui;
    switch (i) {
        case kTnApply: closeTone(true); break;
        case kTnScope:                      // the knobs stay as they are: what is heard goes on one, or on all
            followTone();
            u.toneAll = !u.toneAll;
            u.toneOf = u.sliceSel;
            toast(u.toneAll ? "APPLY: on every slice, in place of their own FX" : "APPLY: on this slice   PAD: another");
            break;
        case kTnPreset: setTone(kTonePreset[(tonePreset() + 1 + (tonePreset() < 0)) % kTonePresets].tone); break;
        case kTnWas:
            u.toneWas = !u.toneWas;
            hearTone();
            break;
        case kTnReset:
            setTone(Tone{});
            toast(u.toneAll ? "APPLY now brings the original back" : "APPLY now brings this slice back as recorded");
            break;
        default: closeTone(false); break;
    }
}

/// REP is in the head: on the pads' tabs, but where STEPS has a note's LEN there.
bool repeatShown() {
    const int t = trackOf(s_ui->tab);
    return t >= 0 && !(s_ui->steps && isMelodic((uint8_t)t));
}
/// Its place in the head has a key: REP, or LEN.
bool repeatPlace() { return trackOf(s_ui->tab) >= 0 && !toning(); }

/// The pads' job on this tab.
void applyPads() {
    const Ui& u = *s_ui;
    int8_t does = (int8_t)trackOf(u.tab);
    if (u.tab == kTabMix) does = u.page == kPageFx ? (int8_t)kPadsFx : u.page == kPagePads ? (int8_t)kDrums : (int8_t)kPadsScreen;
    if (u.handCut || u.copyArmed || toning()) does = kPadsScreen;
    s_padsDo.store(does);
    s_padsRepeat.store(repeatShown());
}

void setTab(Tab t);
void openPicker(Picker p);
void openBrowser(uint8_t track);
void setMetro(bool hear = false, bool save = true);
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
    if (!t) { toast("no audio input in this firmware"); return; }
    if (s_ui->recSrc == crosspad::RecInput::Usb && !t->inputAvailable(crosspad::RecInput::Usb)) {
        t->releaseInput();
        toast("USB: set MIDI + AUDIO in MENU");
        return;
    }
    if (!t->selectInput(s_ui->recSrc)) toast("this input is in use");
}

/* ── Values: everything a turn or a finger can move ───────────────────── */

/// The pad a cell of the 4 x 4 pages stands for: as the pads lie, pad 1 bottom left.
int padOfCell(int i) { return (3 - i / 4) * 4 + i % 4; }
int cellOfPad(int p) { return (3 - p / 4) * 4 + p % 4; }
/// SEQ's two rows, as pads 1-8 lie: A-D under E-H.
int seqOfCell(int i) { return (1 - i / 4) * 4 + i % 4; }

/// EQ's items: a track's three, the high one on top.
int eqBand(int i) { return kEqHigh - i % kEqBands; }

void setRepeat(int i) {
    Ui& u = *s_ui;
    u.repeat = (uint8_t)i;
    if (i) u.repeatLast = u.repeat;
    cmd(CmdType::Repeat, kRepeatTicks[i]);
}

/// On at the rate it had, and the encoder may turn that; off at once.
void toggleRepeat() {
    Ui& u = *s_ui;
    setRepeat(u.repeat ? 0 : u.repeatLast);
    u.edit = u.repeat != 0;
}

Value valueOf(Ref r) {
    const Ui& u = *s_ui;
    switch (r.o) {
        case Obj::Bpm: return {(int)std::lround(u.st.bpm), 40, 240, 1};
        case Obj::Repeat:
            if (!repeatShown()) return {stepLenOf(stepEvent()), 1, kStepPage, 1};
            return {u.repeatLast, 1, kRepeats - 1, 1};
        case Obj::Chip:
            if (editing() || toning()) return {};
            if (u.steps) {
                const Event* e = stepEvent();
                return {e ? e->vel : u.stepVel, 1, 127, 3};
            }
            if (u.tab == kTabDrums) return {u.st.swing, 0, 100, 5};
            if (u.tab == kTabSample && sliceCount()) return {0, -1, 1, 1};
            if (u.tab == kTabBass || u.tab == kTabPitch) return {u.meta.root, 24, 60, 1};
            if (u.tab == kTabMix && u.page == kPageFx) return {u.fxAmount, 0, 100, 5};
            return {};
        case Obj::Key:
            if (editing()) return r.i == kEdStart || r.i == kEdEnd ? trimValue(r.i) : Value{};
            if (toning()) return {};
            if (r.i == kRecGain && u.tab == kTabRec && gainInput() >= 0) {
                const crosspad::IInputGain& g = *crosspad::getPlatformServices().inputGain;
                const int in = gainInput();
                return {(int)std::lround(g.gainDb(in)), (int)std::lround(g.minDbOf(in)), (int)std::lround(g.maxDbOf(in)), (int)std::lround(g.stepDb())};
            }
            if (r.i == 3 && u.tab == kTabPitch) return {u.meta.pitchOct, 0, kPitchOctMax, 1};
            if (r.i == 3 && u.tab == kTabBass) return {u.meta.root / 12, 2, 4, 1};
            return {};
        case Obj::Item:
            if (editing()) return editValue(r.i);
            if (toning()) return {u.tone.v[r.i], kToneRange[r.i].lo, kToneRange[r.i].hi, kToneRange[r.i].step};
            if (u.tab == kTabSample && sliceCount()) return {u.sliceSel, 0, sliceCount() - 1, 1};
            if (u.tab != kTabMix) return {};
            if (u.page == kPageTracks && r.i % 3 == 0) return {u.meta.level[r.i / 3], 0, 100, 2};
            if (u.page == kPageEq) return {snd().eq[r.i / kEqBands][eqBand(r.i)], -kEqMax, kEqMax, 1};
            if (u.page == kPageMaster) return {u.meta.master.knob[r.i], 0, 100, 2};
            if (u.page == kPagePads) {
                const PadMix& m = snd().pads[padOfCell(r.i)];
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
        case Obj::Repeat:
            if (!repeatShown()) {
                u.stepLen = (uint8_t)v;
                if (const Event* e = stepEvent()) setStep(e->vel, v);
            } else if (v != u.repeat) {
                setRepeat(v);
            }
            break;
        case Obj::Chip:
            if (u.steps) {
                u.stepVel = (uint8_t)v;
                if (const Event* e = stepEvent()) setStep(u.stepVel, stepLenOf(e));
            } else if (u.tab == kTabDrums) cmd(CmdType::SetSwing, (uint8_t)v);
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
            if (editing()) { setTrim(r.i, v); break; }
            if (u.tab == kTabRec) {
                crosspad::getPlatformServices().inputGain->setGainDb(gainInput(), (float)v);
                break;
            }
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
            if (editing()) { setEditValue(r.i, v); break; }
            if (toning()) {
                Tone t = u.tone;
                t.v[r.i] = (int8_t)(std::lround((double)v / was.step) * was.step);
                if (!(t == u.tone)) setTone(t);
                break;
            }
            if (u.tab == kTabSample) { u.sliceSel = v; break; }
            if (u.page == kPageTracks) {
                u.trackSel = r.i / 3;
                u.meta.level[r.i / 3] = (uint8_t)v;
            } else if (u.page == kPageEq) {
                u.trackSel = r.i / kEqBands;
                snd().eq[u.trackSel][eqBand(r.i)] = (int8_t)v;
            } else if (u.page == kPageMaster) {
                u.meta.master.knob[r.i] = (uint8_t)v;
            } else {
                PadMix& m = snd().pads[padOfCell(r.i)];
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
    auto place = [&mix](const PadMix& m) { mix((uint32_t)m.level << 16 | (uint32_t)(uint8_t)m.pan << 8 | (uint8_t)m.semis); };
    auto edit = [&mix](int pad, const PadEdit& e) {
        if (!e.any()) return;
        mix((uint32_t)pad << 8 | (uint32_t)e.trim << 3 | (uint32_t)e.fx << 2 | (uint32_t)e.reverse << 1 | e.norm);
        mix(e.start);
        mix(e.end);
        mix((uint32_t)e.hp << 16 | e.lp);
        mix((uint8_t)e.choke);
    };
    for (int q = 0; q < kSeqs; ++q) {
        const SeqSound& o = u.meta.sound[q];
        const Worker::View::Look& l = u.view.look[q];
        mix(0x200u + (uint32_t)q);
        for (const auto& t : o.eq)
            for (int8_t db : t) mix((uint8_t)db);
        for (const PadMix& m : o.pads) place(m);
        for (int8_t v : l.tone.v) mix((uint8_t)v);
        for (int p = 0; p < kPads; ++p) {
            edit(p, o.edit[p]);
            if (o.slice[p].any()) {
                edit(kPads + p, o.slice[p].edit);
                mix((uint32_t)p);
                place(o.slice[p].mix);
            }
            if (!l.sliceTones.has(p)) continue;
            mix(0x100u + (uint32_t)p);
            for (int8_t v : l.sliceTones.tone[p].v) mix((uint8_t)v);
        }
    }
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

/// @p beat to the engine, none: a new, empty one; it is held until the engine has read it.
void loadBeat(std::shared_ptr<const BeatData> beat) {
    Ui& u = *s_ui;
    Cmd c;
    c.type = CmdType::Load;
    c.ptr = beat.get();
    if (!s_engine->pushCmd(c)) { toast("busy: try again"); return; }
    ++u.loadsAsked;
    if (beat) u.loading.push_back(std::move(beat));
}

void newBeat() {
    Ui& u = *s_ui;
    const uint8_t from = u.st.current;           // the kit stays, and how it was set there
    if (from) u.meta.sound[0] = u.meta.sound[from];
    for (int q = 1; q < kSeqs; ++q) {
        u.meta.sound[q] = SeqSound{};
        u.view.look[q] = Worker::View::Look{};
        u.editMask[q] = u.sliceMask[q] = 0;
    }
    applyLevels();
    s_worker->keepSound(from);
    loadBeat(nullptr);
    freshName();
    s_worker->clearSample();
    s_ui->adoptAt = nowMs() + 500;
    toast("new beat");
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
        if (!crosspad_gui::fwViewService().flowSwitchAndRestart(true)) toast("there is no other firmware");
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
                toast("not saved! again to drop the beat");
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
    if (!u.view.hasSample) { toast("record or pick a file first"); return; }
    if (u.handCut) {             // done: what was cut so far
        u.handCut = false;
        s_engine->pushHit(Hit{kSample, (uint8_t)std::min(u.sliceSel, 15), 1});   // the whole sample stops
        if (u.hand.count > 1) s_worker->setCuts(u.hand);
        else toast("no change: hit pads while it plays");
        applyPads();
        return;
    }
    if (u.st.playing) cmd(CmdType::Stop);
    u.steps = false;
    u.handCut = true;
    u.handAt = nowMs();
    u.hand = Slices{};
    u.hand.count = 1;            // pad 1 is the start
    u.hand.end = u.view.sampleFrames;
    applyPads();
    s_engine->pushHit(Hit{kSample, StudioSampler::kWhole, 110});
    toast("CHOP: hit the pads as it plays");
}

/// The chosen pad's hits (its slice's, its note's) out of this sequence.
void clearPad() {
    Ui& u = *s_ui;
    const uint8_t t = (uint8_t)trackOf(u.tab);
    const int pad = t == kDrums ? u.drumSel : t == kSample ? u.sliceSel : u.noteSel[noteIndex()];
    cmd(CmdType::ClearPad, t, isMelodic(t) ? noteForPad(t, (uint8_t)pad) : (uint8_t)pad);
    char b[48];
    std::snprintf(b, sizeof b, "pad %d %s cleared", pad + 1, t == kDrums ? kDrumLabel[pad] : "");
    toast(b);
}

/// The pad's name: its own sound's, else what the kit has there.
std::string padName(int p) {
    const Worker::View& v = s_ui->view;
    return v.ownPads & (1u << p) ? v.padName[p] : kDrumLabel[p];
}

std::string keyLabel(int i) {
    const Ui& u = *s_ui;
    if (toning()) {
        const int p = tonePreset();
        if (i == kTnPreset) return std::string("PRESET\n") + (p < 0 ? "CUSTOM" : kTonePreset[p].name);
        if (i == kTnScope) return u.toneAll ? "ON\nALL" : "ON\nSLICE " + std::to_string(u.sliceSel + 1);
        const char* a[kTnKeys] = {"APPLY", "", "", u.toneWas ? "HEAR\nORIGINAL" : "HEAR\nNEW", "RESET", "CANCEL"};
        return a[i];
    }
    if (editing()) {
        const char* a[kEdKeys] = {"DONE", "START", "END", "REV", "FULL", "NORM", editTrack() == kSample ? "RESET" : "DEL"};
        if (i != kEdStart && i != kEdEnd) return a[i];
        const Value v = trimValue(i);
        char b[32];
        std::snprintf(b, sizeof b, "%s\n%.3f", a[i], (double)v.v / 1000.0);
        return v.ok() ? b : a[i];
    }
    if (trackOf(u.tab) >= 0 && i == kKeySteps) {
        if (!u.steps) return "STEPS";
        char b[32];
        std::snprintf(b, sizeof b, "STEP\n%d.%02d", u.cursor / 16 + 1, u.cursor % 16 + 1);
        return b;
    }
    if (trackOf(u.tab) >= 0 && i >= keyCount(u.tab) - 2) return i == keyCount(u.tab) - 1 ? "CLEAR\nALL" : "CLEAR\nPAD";
    switch (u.tab) {
        case kTabDrums: {
            const char* a[5] = {u.st.rec == kDrums ? "STOP" : "REC", "", kQuantName[(int)u.st.quant], "LOAD", "EDIT"};
            return a[i];
        }
        case kTabRec: {
            if (i == kRecGain) {
                if (gainInput() < 0) return "GAIN\n-";
                char b[24];
                std::snprintf(b, sizeof b, "GAIN\n%+d dB", valueOf({Obj::Key, kRecGain}).v);
                return b;
            }
            const char* a[kRecKeys] = {u.recIn == RecIn::Recording ? "STOP" : "REC", "INPUT", "", u.micClean ? "CLEAN\nON" : "CLEAN\nOFF",
                                       "TO\nSLICER", "TO\nPITCH"};
            return a[i];
        }
        case kTabSample: {
            const char* a[6] = {u.st.rec == kSample ? "STOP" : "REC", "", kChopName[std::min<int>((int)u.view.chopMode, 3)],
                                u.handCut ? "DONE" : "HAND\nCUT", "EDIT", toneOn() ? "FX\nON" : "FX"};
            return a[i];
        }
        case kTabBass:
        case kTabPitch:
            if (i == 0) return u.st.rec == noteTrack() ? "STOP" : "REC";
            if (i == 2) return kScaleName[(int)u.meta.scale];
            if (i == kKeySound) return "REC\nSOUND";
            return "OCT " + std::to_string(noteRoot() / 12 - 2);
        case kTabSeq: {
            if (i == kSeqDouble) {     // what it makes: 1 > 2 bars
                const int bars = u.st.bars;
                return bars >= kMaxBars ? "DOUBLE\nMAX 8" : "DOUBLE\n" + std::to_string(bars) + " > " + std::to_string(bars * 2);
            }
            const char* a[5] = {"NEW", u.copyArmed ? "TO PAD..." : "COPY", "", "+ CHAIN", u.st.chainOn ? "CHAIN\nON" : "CHAIN\nOFF"};
            return a[i];
        }
        default: return kPageLabel[i];
    }
}

/// The sequence twice as long, what it plays in both halves: 1, 2, 4, 8 bars.
void doubleSeq() {
    Ui& u = *s_ui;
    if (u.st.bars >= kMaxBars) { toast("8 bars is the longest"); return; }
    if (!s_seq->canDouble()) { toast("too many notes to double"); return; }
    cmd(CmdType::Double, u.st.current);
    toast((std::string(1, (char)('A' + u.st.current)) + ": " + std::to_string(u.st.bars * 2) + " bars, UNDO takes it back").c_str());
}

void toggleSteps() {
    Ui& u = *s_ui;
    if (!u.steps && u.tab == kTabSample && !sliceCount()) { toast("record or pick a file first"); return; }
    if (u.handCut) startHandCut();
    u.steps = !u.steps;
    u.edit = false;
    u.focus = {Obj::Key, kKeySteps};
    applyPads();
    if (u.steps) toast("TURN: step   CLICK: on / off   PAD: row");
}

void tapKey(int i) {
    Ui& u = *s_ui;
    if (editing()) { tapEditKey(i); return; }
    if (toning()) { tapToneKey(i); return; }
    switch (u.tab) {
        case kTabRec:
            if (i == kRecTake) recClick();
            else if (i == kRecInput) nextRecInput(1);
            else if (i == kRecClean) {
                if (u.recSrc != crosspad::RecInput::Mic) { toast("CLEAN is for the MIC input"); return; }
                u.micClean = !u.micClean;
                toast(u.micClean ? "MIC takes: noise and rumble out" : "MIC takes: as recorded");
            } else if (i != kRecGain) {
                if (u.recIn != RecIn::Off) toast("stop the recording first");
                else u.recPitch = i == kRecPitch;
            }
            return;
        case kTabSeq:
            if (i == 0) newSeq();
            else if (i == 1) {
                u.copyArmed = !u.copyArmed;
                applyPads();
                if (u.copyArmed) toast("pick a place: pad 1-8 or a tile");
            } else if (i == kSeqDouble) {
                doubleSeq();
            } else if (i == kSeqChainAdd) {
                cmd(CmdType::ChainAdd, u.st.current, 1);
                toast((std::string("chain + ") + (char)('A' + u.st.current)).c_str());
            } else {
                ChainStep steps[kChainMax];
                if (!u.st.chainOn && !s_engine->readChain(steps)) toast("chain is empty: + CHAIN adds a sequence");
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
    } else if (i == kKeySteps) toggleSteps();
    else if (u.tab == kTabDrums && i == kKeySample) openBrowser(kDrums);
    else if (u.tab == kTabDrums && i == kKeyEdit) togglePadEdit();
    else if (u.tab == kTabDrums) {
        cmd(CmdType::SetQuant, (uint8_t)(((int)u.st.quant + 1) % 4));
    } else if (u.tab == kTabSample) {
        if (i == 2) s_worker->rechop((ChopMode)(((int)u.view.chopMode + 1) % (int)ChopMode::Hand));
        else if (i == kKeyHand) startHandCut();
        else if (i == kKeyEdit) {
            if (u.handCut) startHandCut();
            togglePadEdit();
        } else openTone();
    } else if (i == kKeySound) {
        u.recPitch = true;
        setTab(kTabRec);
        toast("REC, make a sound, STOP: it is on the pads");
    } else if (i == 2) {
        u.meta.scale = (Scale)(((int)u.meta.scale + 1) % (int)Scale::Count);
        applyKey();
    }
}

void chooseSeq(uint8_t s) {
    Ui& u = *s_ui;
    if (u.copyArmed) {
        if (s != u.st.current) {
            takeSound(u.st.current, s);
            cmd(CmdType::CopySeq, u.st.current, s);
        }
        u.copyArmed = false;
        applyPads();
        toast((std::string("copied ") + (char)('A' + u.st.current) + " > " + (char)('A' + s)).c_str());
        return;
    }
    BeatEngine::SeqInfo info;
    s_engine->readSeqInfo(s, info);
    if (!info.used) { toast("empty: use NEW or COPY"); return; }
    cmd(u.st.playing ? CmdType::Queue : CmdType::Select, s);
}

void nextBars() { cmd(CmdType::SetBars, s_ui->st.current, (uint8_t)(s_ui->st.bars >= kMaxBars ? 1 : s_ui->st.bars * 2)); }

/// REC on the bar: the tab's track, on REC's tab a take, elsewhere the last track.
void barRec() {
    Ui& u = *s_ui;
    if (u.tab == kTabRec) { recClick(); return; }
    const int own = trackOf(u.tab);
    if (u.handCut) startHandCut();
    if (toning()) closeTone(false);              // the pads play again
    cmd(CmdType::Record, (uint8_t)(own >= 0 ? own : u.st.rec >= 0 ? u.st.rec : u.recTrack));
}

/// A click or a touch on something that is not a value.
void act(Ref r) {
    Ui& u = *s_ui;
    switch (r.o) {
        case Obj::Rec: barRec(); break;
        case Obj::Undo: cmd(CmdType::Undo); break;
        case Obj::Metro:
            u.metro.on = !u.metro.on;
            setMetro();
            toast(u.metro.on ? "metronome ON   (hold: options)" : "metronome OFF   (hold: options)");
            break;
        case Obj::Play: cmd(u.st.playing ? CmdType::Stop : CmdType::Play); break;
        case Obj::Sequence: setTab(kTabSeq); break;
        case Obj::Menu: openPicker(Picker::Menu); break;
        case Obj::Tab: setTab((Tab)r.i); break;
        case Obj::Key: tapKey(r.i); break;
        case Obj::Name:
            switch (u.tab) {
                case kTabDrums:
                    if (editing()) openBrowser(kDrums);
                    else openPicker(Picker::Kit);
                    break;
                case kTabSample: openPicker(Picker::Sample); break;
                case kTabBass: openPicker(Picker::Bass); break;
                case kTabPitch: openPicker(Picker::Pitch); break;
                case kTabRec: openPicker(Picker::Sample); break;
                default:
                    if (u.tab == kTabMix && u.page == kPagePads) openBrowser(kDrums);
                    else openPicker(Picker::Beat);
                    break;
            }
            break;
        case Obj::Chip:
            if (editing()) hearEdit();
            else if (toning()) hearTone();
            else if (u.tab == kTabSeq) nextBars();
            else if (u.tab == kTabRec) nextRecInput(1);
            else if (u.tab == kTabMix && u.page == kPageMaster) {
                u.meta.master.on = !u.meta.master.on;
                applyLevels();
            } else if (u.tab == kTabMix && u.page == kPagePads) {
                u.padParam = (PadParam)((u.padParam + 1) % kPadParams);
            } else if (u.tab == kTabMix && u.page == kPageEq) {
                for (int8_t& db : snd().eq[u.trackSel]) db = 0;
                applyLevels();
            } else if (u.tab == kTabMix && u.page == kPageTracks) {
                if (u.st.frozen[u.trackSel]) cmd(CmdType::Freeze, (uint8_t)u.trackSel);
                else s_worker->freeze((uint8_t)u.trackSel, u.st.current, u.meta);
            }
            break;
        case Obj::Item:
            if (u.tab == kTabDrums) {
                hearLane(r.i);
            } else if (u.tab == kTabSeq) chooseSeq((uint8_t)seqOfCell(r.i));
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
        toast("USB: set MIDI + AUDIO in MENU");
        return false;
    }
    if (!t->startRecording()) {
        toast("cannot record from this input");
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

/// A take is on the card: to the pad that was held, cut to SLICER, or PITCH's instrument.
void takeDone(const crosspad::RecStatus& rs) {
    Ui& u = *s_ui;
    u.recIn = RecIn::Off;
    if (u.recDrop) {
        if (!rs.file.empty()) crosspad::getFileSystem().remove(rs.file.c_str());   // our own, a moment old
        return;
    }
    if (!rs.error.empty()) { toast(("recording: " + rs.error).c_str()); return; }
    if (rs.file.empty()) return;
    const bool clean = u.micClean && u.recSrc == crosspad::RecInput::Mic;
    if (u.recPad >= 0) {
        u.drumSel = u.recPad;
        for (SeqSound& q : u.meta.sound) q.pads[u.recPad] = PadMix{};
        applyLevels();
        s_worker->loadPad((uint8_t)u.recPad, rs.file, true, clean);
        return;
    }
    if (u.recPitch) {
        s_worker->loadNotes(kPitch, rs.file, true, clean);
        setTab(kTabPitch);    // straight to playing it
        return;
    }
    s_worker->loadSample(rs.file, clean);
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

/* ── The metronome ─────────────────────────────────────────────────────── */

enum MetroRow : int { kMetroOn, kMetroCount, kMetroWhen, kMetroDiv, kMetroSound, kMetroVolume, kMetroRows };
constexpr const char* kCountName[] = {"OFF", "1 BAR", "2 BARS"};
constexpr const char* kClickName[BeatPlayer::kClickSounds] = {"BEEP", "WOOD", "TICK"};
constexpr const char *kMetroNs = "beatflow", *kMetroKey = "metro";

/// To the engine and the player, and kept by the board; @p hear: one click, as it is now.
void setMetro(bool hear, bool save) {
    const auto& m = s_ui->metro;
    cmd(CmdType::Metronome, (uint8_t)Metro::On, m.on);
    cmd(CmdType::Metronome, (uint8_t)Metro::Always, m.always);
    cmd(CmdType::Metronome, (uint8_t)Metro::Division, m.div);
    cmd(CmdType::Metronome, (uint8_t)Metro::CountIn, m.countIn);
    s_player->setClick(m.sound, m.volume, hear);
    if (crosspad::IKeyValueStore* kv = save ? crosspad::getPlatformServices().kvStore : nullptr)
        kv->saveI32(kMetroNs, kMetroKey, m.on | m.always << 1 | m.div << 2 | m.countIn << 5 | m.sound << 7 | m.volume << 9);
}

void loadMetro() {
    crosspad::IKeyValueStore* kv = crosspad::getPlatformServices().kvStore;
    const int32_t v = kv ? kv->readI32(kMetroNs, kMetroKey, -1) : -1;
    if (v < 0) return;
    auto& m = s_ui->metro;
    m.on = v & 1;
    m.always = v >> 1 & 1;
    m.div = (uint8_t)(v >> 2 & 7);
    m.countIn = (uint8_t)std::min<int32_t>(v >> 5 & 3, 2);
    m.sound = (uint8_t)std::min<int32_t>(v >> 7 & 3, BeatPlayer::kClickSounds - 1);
    m.volume = (uint8_t)std::min<int32_t>(v >> 9 & 127, 100);
}

std::string metroText(int i) {
    const auto& m = s_ui->metro;
    switch (i) {
        case kMetroOn: return std::string("Metronome: ") + (m.on ? "ON" : "OFF");
        case kMetroCount: return std::string("Count-in before REC: ") + kCountName[m.countIn];
        case kMetroWhen: return std::string("Clicks: ") + (m.always ? "in REC and PLAY" : "in REC only");
        case kMetroDiv: return "Every: 1/" + std::to_string(4 * m.div);
        case kMetroSound: return std::string("Sound: ") + kClickName[m.sound];
        default: return "Volume: " + std::to_string(m.volume) + "%";
    }
}

/// A row's next value.
void metroChosen(int i) {
    auto& m = s_ui->metro;
    switch (i) {
        case kMetroOn: m.on = !m.on; break;
        case kMetroCount: m.countIn = (uint8_t)((m.countIn + 1) % 3); break;
        case kMetroWhen: m.always = !m.always; break;
        case kMetroDiv: m.div = m.div == 1 ? 2 : m.div == 2 ? 4 : 1; break;
        case kMetroSound: m.sound = (uint8_t)((m.sound + 1) % BeatPlayer::kClickSounds); break;
        default: m.volume = (uint8_t)(m.volume >= 100 ? 25 : m.volume + 25); break;
    }
    setMetro(i == kMetroSound || i == kMetroVolume);
}

std::string settingText(int i) {
    const auto& st = s_ui->st;
    char b[64];
    switch (i) {
        case kSetSave: return "Save now";
        case kSetNew: return "New beat";
        case kSetOpen: return "Open a beat";
        case kSetExport: return "Export to WAV";
        case kSetRename: std::snprintf(b, sizeof b, "Name of sequence %c: %s", 'A' + st.current, s_seq->name[0] ? s_seq->name : "-"); break;
        case kSetUsb: std::snprintf(b, sizeof b, "USB: %s", usbAudioOn() ? "MIDI + AUDIO" : "MIDI + SERIAL"); break;
        case kSetOut1: std::snprintf(b, sizeof b, "Out 1: %u%%", cfg().masterFX.outVolumeCodec[1][0]); break;
        case kSetOut2: std::snprintf(b, sizeof b, "Out 2 and speakers: %u%%", cfg().masterFX.outVolumeCodec[0][0]); break;
        case kSetSpeaker: std::snprintf(b, sizeof b, "Speakers: %s", cfg().masterFX.speakersEnabled ? "ON" : "OFF"); break;
        case kSetPads: std::snprintf(b, sizeof b, "Pad brightness: %u%%", (unsigned)cfg().RGBbrightness * 100 / 255); break;
        case kSetScreen: std::snprintf(b, sizeof b, "Screen brightness: %u%%", cfg().LCDbrightness); break;
        case kSetMetronome: std::snprintf(b, sizeof b, "Metronome: %s, count-in %s", s_ui->metro.on ? "ON" : "OFF", kCountName[s_ui->metro.countIn]); break;
        default: return "Exit to CrossPad Studio";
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
        case kSetMetronome: openPicker(Picker::Metro); break;
        default: closeOverlay(); u.confirm = Confirm::Leave; break;
    }
}

/// CLEAR ALL's rows: from the least to everything.
enum ClearRow : int { kClearTrack, kClearSeq, kClearSound, kClearBeat };
int clearRow(int i) { return s_ui->tab != kTabDrums && i >= kClearSound ? kClearBeat : i; }

std::string clearText(int i) {
    const Ui& u = *s_ui;
    const std::string seq = std::string("sequence ") + (char)('A' + u.st.current);
    switch (clearRow(i)) {
        case kClearTrack: return std::string("Notes: ") + kTrackName[trackOf(u.tab)] + ", " + seq;
        case kClearSeq: return "Notes: all, " + seq;
        case kClearSound: return "Sound of pad " + std::to_string(u.drumSel + 1) + ": " + padName(u.drumSel);
        default: return "EVERYTHING: a new, empty beat";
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
    toast("cleared");
}

const std::vector<ListEntry>* pickList() {
    switch (s_ui->picker) {
        case Picker::Kit: return &s_ui->view.kits.all();
        case Picker::Bass: return &s_ui->view.basses.all();
        case Picker::Pitch: return &s_ui->view.pitches.all();
        case Picker::Sample: return &s_ui->view.samples.all();
        case Picker::Beat: return &s_ui->view.beats.all();
        default: return nullptr;
    }
}

bool isKitFile(const ListEntry& e) { return e.path.size() > 5 && e.path.compare(e.path.size() - 5, 5, ".json") == 0; }

// ── Browse: the card's folders ──

bool browseReady() { return s_ui->view.browseRev && s_ui->view.browsed == s_ui->way.back().path; }
/// The rows before the folder's own: the way back.
int browseFirst() { return s_ui->way.size() > 1 ? 1 : 0; }

const ListEntry* browseEntry(int i) {
    const auto& l = s_ui->view.folderEntries;
    i -= browseFirst();
    return browseReady() && i >= 0 && i < (int)l.size() ? &l[(size_t)i] : nullptr;
}

/// The track a list's sounds go to when it begins with the way to the browser; -1.
int pickTrack() {
    switch (s_ui->picker) {
        case Picker::Sample: return kSample;
        case Picker::Bass: return kBass;
        case Picker::Pitch: return kPitch;
        default: return -1;
    }
}
int pickFirst() { return pickTrack() >= 0 ? 1 : 0; }

int pickCount() {
    if (s_ui->picker == Picker::Menu) return kSettingRows;
    if (s_ui->picker == Picker::Metro) return kMetroRows;
    if (s_ui->picker == Picker::Clear) return s_ui->tab == kTabDrums ? 4 : 3;
    if (s_ui->picker == Picker::Browse) return browseFirst() + (browseReady() ? (int)s_ui->view.folderEntries.size() : 0);
    const auto* l = pickList();
    return l ? (int)l->size() + pickFirst() : 0;
}

std::string pickText(int i) {
    if (s_ui->picker == Picker::Menu) return settingText(i);
    if (s_ui->picker == Picker::Metro) return metroText(i);
    if (s_ui->picker == Picker::Clear) return clearText(i);
    if (s_ui->picker == Picker::Browse) {
        const ListEntry* e = browseEntry(i);
        return !e ? LV_SYMBOL_LEFT "  BACK" : e->dir ? LV_SYMBOL_DIRECTORY "  " + e->name : e->name;
    }
    if (i < pickFirst()) return LV_SYMBOL_DIRECTORY "  BROWSE THE CARD";
    return (*pickList())[(size_t)(i - pickFirst())].name;
}

bool overlayOpen() { return s_ui->picker != Picker::None || s_ui->confirm != Confirm::None; }

void openPicker(Picker p) {
    Ui& u = *s_ui;
    u.picker = p;
    u.edit = false;
    u.pickSel = 0;
    if (p == Picker::Kit) u.pickSel = std::max(0, u.view.kit);
    if (p == Picker::Bass) u.pickSel = 1 + std::max(0, u.view.bass);
    if (p == Picker::Pitch) u.pickSel = 1 + std::max(0, u.view.pitch);
    u.pickAt = 0;
    u.heard.clear();
}

void hushPick() {
    Ui& u = *s_ui;
    if (!u.heard.empty() && tools()) tools()->stopPreview();
    u.heard.clear();
    u.pickAt = 0;
}

/// The folder at the end of the way, read again: what is on the card may have changed.
void readFolder() {
    Ui& u = *s_ui;
    hushPick();
    u.pickSel = u.way.back().sel;
    s_worker->browse(u.way.back().path);
}

/// Where it was left the last time.
void openBrowser(uint8_t track) {
    openPicker(Picker::Browse);
    s_ui->browseFor = track;
    readFolder();
}

/// A folder up; false at the start.
bool browseUp() {
    Ui& u = *s_ui;
    if (u.way.size() < 2) return false;
    u.way.pop_back();
    readFolder();
    return true;
}

void browseChosen(int i) {
    Ui& u = *s_ui;
    if (i < browseFirst()) { browseUp(); return; }
    const ListEntry* at = browseEntry(i);
    if (!at) return;
    const ListEntry e = *at;
    u.way.back().sel = i;
    if (e.dir) {
        u.way.push_back({e.path, 1});
        readFolder();
        return;
    }
    if (u.browseFor == kSample) {
        closeOverlay();
        s_worker->loadSample(e.path);
        u.sliceSel = 0;
        setTab(kTabSample);
        return;
    }
    hushPick();                  // it stays open: the next pad, the next sound
    if (u.browseFor != kDrums) s_worker->loadNotes(u.browseFor, e.path);
    else s_worker->loadPad((uint8_t)u.drumSel, e.path, false);
}

void closeOverlay() {
    Ui& u = *s_ui;
    if (u.picker == Picker::Browse) u.way.back().sel = u.pickSel;
    if (s_settingEdit) {
        s_settingEdit = false;
        saveDeviceSettings();
    }
    hushPick();
    u.picker = Picker::None;
    u.confirm = Confirm::None;
}

void pickChosen(int i) {
    Ui& u = *s_ui;
    if (i < 0 || i >= pickCount()) return;
    if (u.picker == Picker::Menu) { settingChosen(i); return; }
    if (u.picker == Picker::Metro) { metroChosen(i); return; }
    if (u.picker == Picker::Browse) { browseChosen(i); return; }
    if (i < pickFirst()) { openBrowser((uint8_t)pickTrack()); return; }
    if (u.picker == Picker::Clear) {
        closeOverlay();
        clearChosen(i);
        return;
    }
    const Picker p = u.picker;
    const ListEntry e = (*pickList())[(size_t)(i - pickFirst())];
    closeOverlay();
    switch (p) {
        case Picker::Kit:
            for (SeqSound& q : u.meta.sound) std::fill(q.pads, q.pads + kPads, PadMix{});   // a kit comes with its own balance
            applyLevels();
            s_worker->loadKit(i);
            break;
        case Picker::Bass: s_worker->loadInstrument(kBass, i - 1); break;
        case Picker::Pitch: s_worker->loadInstrument(kPitch, i - 1); break;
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

/// A file the list rests on is heard, before it is loaded; with the beat, while it plays.
void hearPick() {
    Ui& u = *s_ui;
    if (!u.pickAt || nowMs() - u.pickAt < 250 || (u.picker != Picker::Sample && u.picker != Picker::Browse)) return;
    u.pickAt = 0;
    const ListEntry* e = u.picker == Picker::Browse ? browseEntry(u.pickSel)
                       : u.pickSel >= pickFirst() ? &(*pickList())[(size_t)(u.pickSel - pickFirst())] : nullptr;
    if (!e || e->dir || isKitFile(*e) || !tools() || u.st.rec >= 0) {
        hushPick();
        return;
    }
    if (tools()->preview(e->path, 0, 0, false)) u.heard = e->path;
}

/* ── The encoder's way over the screen ─────────────────────────────────── */

int itemCount() {
    const Ui& u = *s_ui;
    switch (u.tab) {
        case kTabDrums: return editing() ? (int)kEditValues : 4;
        case kTabSample: return !sliceCount() ? 0 : editing() ? (int)kEditValues : toning() ? (int)kToneKnobs : 1;
        case kTabSeq: return kSeqs;
        case kTabMix: return u.page == kPageTracks || u.page == kPageEq ? kTracks * 3 : u.page == kPageMaster ? (int)kMasterKnobs : 16;
        default: return 0;
    }
}

/// Everything that can be chosen now, as it is read: top to bottom, left to right.
std::vector<Ref> objects() {
    std::vector<Ref> o = {{Obj::Bpm, 0},  {Obj::Sequence, 0}, {Obj::Menu, 0}, {Obj::Rec, 0}, {Obj::Undo, 0},
                          {Obj::Play, 0}, {Obj::Metro, 0},    {Obj::Name, 0}, {Obj::Chip, 0}};
    if (repeatPlace()) o.push_back({Obj::Repeat, 0});
    for (int i = 0; i < itemCount(); ++i) o.push_back({Obj::Item, (uint8_t)i});
    for (int i = 0; i < keyCount(s_ui->tab); ++i) o.push_back({Obj::Key, keyAt(s_ui->tab, i)});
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
        if (s_ui->page == kPageTracks || s_ui->page == kPageEq) s_ui->trackSel = s_ui->focus.i / 3;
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
    if (!u.edit) {
        if (u.steps) moveStep(d);
        else moveFocus(d);
        return;
    }
    const Value v = valueOf(u.focus);
    if (v.ok()) setValue(u.focus, v.v + d * v.step);
    else u.edit = false;
}

void encoderClick() {
    Ui& u = *s_ui;
    if (u.confirm != Confirm::None) confirmYes();
    else if (u.picker != Picker::None) pickChosen(u.pickSel);
    else if (u.edit) {
        const bool trims = editing() && u.focus.o == Obj::Key && !u.fine;     // coarse, then fine, then done
        if (trims) toast("fine: 1 ms a step");
        u.fine = u.edit = trims;
    }
    else if (u.steps) toggleStep();
    else if (u.focus.o == Obj::Repeat) toggleRepeat();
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
    if (u.picker == Picker::Browse && browseUp()) return true;
    if (overlayOpen()) closeOverlay();
    else if (u.edit) u.edit = u.fine = false;
    else if (u.steps) toggleSteps();
    else if (editing()) togglePadEdit();
    else if (toning()) closeTone(false);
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
    ++u.padHits;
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
            if (pad >= sliceCount()) break;
            u.sliceSel = pad;
            if (toning()) hearTone();
            break;
        case kTabSeq:
            if (pad < 8) chooseSeq(pad);
            else if (pad < 8 + kTracks) cmd(CmdType::Mute, (uint8_t)(pad - 8), u.st.mute[pad - 8] ? 0 : 1);
            else if (pad == 12) newSeq();
            else if (pad == 13) nextBars();
            else if (pad == 14) {
                cmd(CmdType::ChainClear);
                toast("chain cleared");
            } else tapKey(kSeqChain);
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
    bool all = false;            // whatever its track plays
};
Lane s_lanes[4];

void chooseLanes() {
    if (s_ui->tab == kTabSample) {       // STEPS there: four slices, the chosen one among them
        const int first = s_ui->sliceSel / 4 * 4;
        for (int k = 0; k < 4; ++k)
            s_lanes[k] = Lane{kSample, (uint8_t)(first + k), first + k < sliceCount() ? "SLICE " + std::to_string(first + k + 1) : "", C_SAMPLE};
        return;
    }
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
    s_lanes[3] = Lane{kSample, 0, "SLICER", C_SAMPLE, true};
}

/// A lane touched or clicked: its pad is the one chosen, and it is heard.
void hearLane(int i) {
    const Lane& l = s_lanes[i];
    if (l.track == kDrums) s_ui->drumSel = l.id;
    s_engine->pushHit(Hit{l.track, l.track == kDrums ? l.id : (uint8_t)s_ui->sliceSel, 110});
}

void drawLanes(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const int n = stepsShown(), first = stepsFirst(), now = u.step % steps() - first;
    constexpr int32_t kLaneH = 25, kNameW = kLaneNameW;
    const int32_t cw = (kW - kNameW) / n, gap = cw > 2 ? 2 : 1;   // eight bars: no air between the steps
    for (int k = 0; k < 4; ++k) {
        const Lane& ln = s_lanes[k];
        const int32_t y = y0 + k * kLaneH;
        const bool sel = !ln.all && ln.id == (ln.track == kDrums ? u.drumSel : u.sliceSel);
        rect(l, 2, y, kNameW - 4, y + kLaneH - 3, sel ? ln.color : C_KEY, kRound);
        write(l, 5, y, kNameW - 9, kLaneH - 2, ln.name, sel ? C_DARK : ln.color, kSmall);
        uint8_t hit[kMaxBars * 16] = {};          // how hard
        const EventList& list = s_seq->tracks[ln.track];
        for (uint16_t i = 0; i < list.count; ++i) {
            const int at = list.ev[i].tick / kStepTicks - first;
            if (at >= 0 && at < n && (ln.all || list.ev[i].id == ln.id)) hit[at] = std::max(hit[at], list.ev[i].vel);
        }
        for (int s = 0; s < n; ++s) {
            const int32_t x = kNameW + s * cw, y2 = y + kLaneH - 3;
            const bool head = u.st.playing && s == now;
            const uint32_t empty = head ? C_LOW : (s / 4) % 2 ? C_KEY : C_LINE;
            const int32_t top = u.steps ? y + (kLaneH - 8) * (127 - hit[s]) / 127 : y;   // STEPS shows the velocity
            if (!hit[s] || top > y) rect(l, x, y, x + cw - gap, y2, empty);
            if (hit[s]) rect(l, x, top, x + cw - gap, y2, ln.color);
            if (hit[s] && head) rect(l, x, y, x + cw - gap, y + 3, 0xFFFFFF);
        }
        if (u.steps && sel) {
            const int32_t x = kNameW + (u.cursor - first) * cw;
            frame(l, x - 1, y - 1, x + cw - 1, y + kLaneH - 2, 0xFFFFFF, 2);
        }
    }
}

void drawRec(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const bool on = u.recIn == RecIn::Recording;
    const int32_t wide = (int32_t)(u.peak * (kW - 20));
    rect(l, 2, y0, kW - 3, y0 + kContentH - 3, C_KEY, kRound);
    rect(l, 10, y0 + 8, kW - 11, y0 + 27, C_BG, 4);
    rect(l, 10, y0 + 8, 9 + wide, y0 + 27, u.peak > 0.95f ? C_REC : on ? C_AMBER : C_MINT, 4);
    char b[64];
    if (on && u.recPad >= 0) std::snprintf(b, sizeof b, "RECORDING TO PAD %d: %.1f s", u.recPad + 1, (double)(nowMs() - u.recStart) / 1000.0);
    else if (on) std::snprintf(b, sizeof b, "RECORDING TO %s: %.1f s", u.recPitch ? "PITCH" : "SLICER", (double)(nowMs() - u.recStart) / 1000.0);
    else std::snprintf(b, sizeof b, "%s", u.recIn == RecIn::Waiting ? "saving the take..." : "READY");
    write(l, 10, y0 + 33, kW - 20, 22, b, on ? C_REC : C_TEXT);
    write(l, 10, y0 + 57, kW - 20, 18, "HOLD A PAD: records onto it, let go = done", C_ACCENT, kSmall);
    write(l, 10, y0 + 75, kW - 20, 18, u.recPitch ? "REC: one sound, played as notes in PITCH, 8 s at most" : "REC: a longer sample, chopped in SLICER", C_MUTED, kSmall);
}

void drawWave(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const Worker::View& v = u.view;
    rect(l, 0, y0, kW - 1, y0 + kContentH - 3, C_KEY, kRound);
    if (!v.hasSample || !v.sampleFrames) {
        write(l, 0, y0, kW, kContentH, "record in REC, or tap the name and pick a file", C_MUTED, kSmall, LV_TEXT_ALIGN_CENTER);
        return;
    }
    const Slices& s = u.handCut ? u.hand : v.slices;
    constexpr int32_t kNumH = 14;
    const int32_t top = y0 + kNumH, h = kContentH - kNumH - 5, mid = top + h / 2;
    auto xOf = [&](uint32_t f) { return (int32_t)((uint64_t)f * kW / v.sampleFrames); };
    const int sel = u.sliceSel;
    if (sel < s.count) rect(l, xOf(s.start[sel]), top, xOf(s.endOf(sel)) - 1, top + h, 0x4A3320);
    const uint8_t (&wave)[152] = lookOn().wave;
    const int cols = (int)sizeof wave;
    for (int i = 0; i < cols; ++i) {
        const uint32_t f = (uint32_t)((uint64_t)v.sampleFrames * i / cols);
        const bool in = sel < s.count && f >= s.start[sel] && f < s.endOf(sel);
        const int32_t bh = 2 + wave[i] * (h - 6) / 100, x = i * kW / cols;
        rect(l, x, mid - bh / 2, x + 1, mid + bh / 2, in ? C_SAMPLE : C_ACCENT);
    }
    for (int i = 0; i < s.count; ++i) {
        const int32_t x = xOf(s.start[i]);
        if (i) rect(l, x, y0 + 2, x, top + h, i == sel ? C_SAMPLE : C_LOW);
        if (xOf(s.endOf(i)) - x > 12) write(l, x + 3, y0, 18, kNumH, std::to_string(i + 1), i == sel ? C_SAMPLE : C_MUTED, kSmall);
    }
    const int32_t at = s_player->sampler().wholeAt();
    if (u.handCut && at >= 0) rect(l, xOf((uint32_t)at), top, xOf((uint32_t)at) + 1, top + h, 0xFFFFFF);
}

void drawRoll(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const Scale scale = u.meta.scale;
    const uint8_t steps0 = scaleSteps(scale), rows = steps0 + 1;   // the scale and its octave
    const int32_t rh = kContentH / rows;
    const int n = stepsShown(), first = stepsFirst(), now = u.step % steps() - first;
    constexpr int32_t kNameW = kRollNameW;
    const int32_t cw = (kW - kNameW) / n, gap = cw > 2 ? 2 : 1;   // eight bars: no air between the steps
    const uint32_t color = kTrackColor[noteTrack()];
    const int f = u.noteSel[noteIndex()], frow = f == steps0 ? steps0 : f % steps0;
    for (uint8_t r = 0; r < rows; ++r) {
        const uint8_t deg = rows - 1 - r;   // the top row is the highest
        const int32_t y = y0 + r * rh;
        const bool root = scaleIsRoot(scale, deg);
        rect(l, 2, y, kNameW - 3, y + rh - 2, deg == frow ? color : C_KEY, 3);
        write(l, 5, y, kNameW - 8, rh - 1, noteName(scaleNote(scale, noteRoot(), deg)), deg == frow ? C_DARK : root ? color : C_MUTED, kSmall);
        for (int s = 0; s < n; ++s) {
            const int32_t x = kNameW + s * cw;
            const bool head = u.st.playing && s == now;
            rect(l, x, y, x + cw - gap, y + rh - 2, head ? C_LOW : root ? 0x353B44 : (s / 4) % 2 ? C_KEY : C_LINE);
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
        const int32_t x1 = kNameW + ((int32_t)ev.tick - first * kStepTicks) * cw / kStepTicks;
        const int32_t x2 = std::min<int32_t>(kNameW + n * cw - gap, x1 + std::max<int32_t>(cw - gap, (int32_t)ev.len * cw / kStepTicks - 2));
        rect(l, std::max(x1, kNameW), y, x2, y + rh - 2, pad > steps0 ? 0xFFFFFF : color, 2);
    }
    if (u.steps) {
        const int32_t x = kNameW + (u.cursor - first) * cw, y = y0 + (rows - 1 - frow) * rh;
        frame(l, x - 1, y - 1, x + cw - 1, y + rh - 1, C_ACCENT, 2);
    }
}

/// Where item @p i of the content stands, in the content's own pixels.
lv_area_t itemArea(int i) {
    const Ui& u = *s_ui;
    if (editing()) return {i * kW / kEditValues + 2, 0, (i + 1) * kW / kEditValues - 3, 35};
    if (toning()) return {i % 4 * 80 + 2, i / 4 * 34, i % 4 * 80 + 77, i / 4 * 34 + 31};
    switch (u.tab) {
        case kTabDrums: return {2, i * 25, 60, i * 25 + 22};
        case kTabSample: return {0, 0, kW - 1, kContentH - 3};
        case kTabSeq: return {i % 4 * 80 + 2, i / 4 * 39, i % 4 * 80 + 77, i / 4 * 39 + 35};
        default: break;
    }
    if (u.page == kPageTracks) {         // Studio's channel strips: the fader, M and S under it
        const int32_t x = i / 3 * 80 + 2;
        if (i % 3 == 0) return {x, 0, x + 75, 73};
        return {i % 3 == 1 ? x : x + 39, 76, i % 3 == 1 ? x + 36 : x + 75, 99};
    }
    if (u.page == kPageEq) return {i / 3 * 80 + 2, 14 + i % 3 * 29, i / 3 * 80 + 77, 14 + i % 3 * 29 + 26};
    if (u.page == kPageMaster) return {i % 3 * 107 + 2, i / 3 * 51, i % 3 * 107 + 103, i / 3 * 51 + 47};
    return {i % 4 * 80 + 2, i / 4 * 25, i % 4 * 80 + 77, i / 4 * 25 + 22};
}

/// A key with its value as a line along its foot: from the left, or out from the middle.
void drawBar(lv_layer_t* l, const lv_area_t& a, const Value& v, uint32_t color) {
    rect(l, a.x1, a.y1, a.x2, a.y2, C_KEY, kRound);
    const int32_t y1 = a.y2 - 5, y2 = a.y2 - 3, left = a.x1 + 6, span = a.x2 - a.x1 - 12;
    rect(l, left, y1, left + span, y2, C_LOW, 1);
    auto x = [&](int at) { return left + span * (at - v.lo) / (v.hi - v.lo); };
    if (v.lo < 0) {
        const int32_t zero = x(0), at = x(v.v);
        rect(l, std::min(zero, at) - 1, y1, std::max(zero, at) + 1, y2, color, 1);
    } else if (v.v > v.lo) {
        rect(l, left, y1, x(v.v), y2, color, 1);
    }
}

/// EDIT: the values, the whole file with what plays of it, START in green and END in red as the Sampler has them.
constexpr int32_t kEditWaveY = 39, kEditWaveH = 46;
int32_t editX(int ms) { return (int32_t)((int64_t)ms * (kW - 1) / std::max(1, editLenMs())); }

void drawEdit(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    const uint32_t color = editColor();
    const PadEdit e = editNow();
    static const char* const kName[kEditValues] = {"VOL", "PAN", "PITCH", "HP", "LP", "CHOKE"};
    for (int i = 0; i < kEditValues; ++i) {
        lv_area_t a = itemArea(i);
        a.y1 += y0;
        a.y2 += y0;
        const Value v = editValue(i);
        std::string t = "-";
        if (i == kEvHp) t = v.ok() ? hzText(e.hp) : t;
        else if (i == kEvLp) t = v.ok() ? hzText(e.lp) : t;
        else if (i == kEvChoke) t = v.ok() && v.v ? std::to_string(v.v) : v.ok() ? "OFF" : t;
        else t = (i != kEvVol && v.v > 0 ? "+" : "") + std::to_string(v.v);
        if (v.ok()) drawBar(l, a, v, color);
        else rect(l, a.x1, a.y1, a.x2, a.y2, C_KEY, kRound);
        const int32_t aw = a.x2 - a.x1 + 1;
        write(l, a.x1, a.y1 + 2, aw, 12, kName[i], C_MUTED, kSmall, LV_TEXT_ALIGN_CENTER);
        write(l, a.x1, a.y1 + 13, aw, 16, t, v.ok() ? C_TEXT : C_LOW, kFont, LV_TEXT_ALIGN_CENTER);
    }
    const int32_t top = y0 + kEditWaveY, bottom = top + kEditWaveH, mid = top + kEditWaveH / 2;
    rect(l, 0, top, kW - 1, y0 + kContentH - 3, C_KEY, kRound);
    if (!editCuts()) {
        write(l, 0, top, kW, kContentH - kEditWaveY - 3, editReady() ? "no sample on this pad: tap its name to pick one" : "reading the sample...", C_MUTED, kSmall, LV_TEXT_ALIGN_CENTER);
        return;
    }
    const int from = trimValue(kEdStart).v, to = editEndMs(e);
    const int32_t x1 = editX(from), x2 = editX(to);
    const auto& s = u.view.padSound;
    const int cols = (int)sizeof s.wave;
    for (int i = 0; i < cols; ++i) {
        const int32_t x = i * kW / cols, h = 2 + s.wave[i] * (kEditWaveH - 6) / 100;
        rect(l, x, mid - h / 2, x + 1, mid + h / 2, x >= x1 && x <= x2 ? color : C_LOW);
    }
    const bool one = u.focus == Ref{Obj::Key, kEdStart}, two = u.focus == Ref{Obj::Key, kEdEnd};
    rect(l, std::max<int32_t>(0, x1 - one), top + 1, x1 + 1, bottom, C_MINT);
    rect(l, x2 - 1, top + 1, std::min<int32_t>(kW - 1, x2 + two), bottom, C_REC);
    char b[80];
    std::snprintf(b, sizeof b, "plays %.3f - %.3f s of %.3f s%s%s", from / 1000.0, to / 1000.0, editLenMs() / 1000.0, e.reverse ? ", backwards" : "", e.norm ? ", NORM" : "");
    write(l, 6, bottom + 1, kW - 12, 13, b, C_MUTED, kSmall);
}

/// FX: a knob a tile, its line out from nothing.
void drawTone(lv_layer_t* l, int32_t y0) {
    for (int i = 0; i < kToneKnobs; ++i) {
        lv_area_t a = itemArea(i);
        a.y1 += y0;
        a.y2 += y0;
        const Value v = valueOf({Obj::Item, (uint8_t)i});
        const int32_t aw = a.x2 - a.x1 + 1;
        drawBar(l, a, v, s_ui->toneWas ? C_MUTED : C_SAMPLE);
        const char* unit = i == kToneLow || i == kToneHigh ? " dB" : i == kTonePitch ? " st" : "";
        write(l, a.x1 + 6, a.y1 + 1, aw - 12, 12, kToneLabel[i], C_MUTED, kSmall);
        write(l, a.x1 + 6, a.y1 + 11, aw - 12, 15, (v.lo < 0 && v.v > 0 ? "+" : "") + std::to_string(v.v) + unit,
              v.v && !s_ui->toneWas ? C_TEXT : C_MUTED, &lv_font_montserrat_14);
    }
}

/// A channel of Studio's mixer: its colour on top, the name, the fader, dB.
void drawStrip(lv_layer_t* l, const lv_area_t& a, int t, const Value& v) {
    const Ui& u = *s_ui;
    const uint32_t color = u.st.mute[t] ? C_LOW : kTrackColor[t];
    const int32_t aw = a.x2 - a.x1 + 1, mid = a.x1 + aw / 2;
    rect(l, a.x1, a.y1, a.x2, a.y2, C_KEY, kRound);
    rect(l, a.x1 + 4, a.y1, a.x2 - 4, a.y1 + 1, color);
    write(l, a.x1 + 2, a.y1 + 3, aw - 4, 14, std::string(kTrackName[t]) + (u.st.frozen[t] ? " *" : ""), C_TEXT, kSmall, LV_TEXT_ALIGN_CENTER);
    constexpr int32_t kTop = 22, kRun = 34;
    const int32_t y = a.y1 + kTop + kRun - kRun * v.v / 100;
    rect(l, mid - 1, a.y1 + kTop, mid + 1, a.y1 + kTop + kRun, C_LOW, 1);
    rect(l, mid - 1, y, mid + 1, a.y1 + kTop + kRun, color, 1);
    rect(l, mid - 14, y - 4, mid + 13, y + 3, C_TEXT, 3);
    char b[16];
    if (v.v) std::snprintf(b, sizeof b, "%.1f dB", 20.0 * std::log10(v.v / 100.0));
    write(l, a.x1 + 2, a.y2 - 13, aw - 4, 13, v.v ? b : "silent", C_MUTED, kSmall, LV_TEXT_ALIGN_CENTER);
}

void drawSeq(lv_layer_t* l, int32_t y0) {
    const Ui& u = *s_ui;
    BeatEngine::SeqInfo info;
    for (int i = 0; i < kSeqs; ++i) {
        lv_area_t a = itemArea(seqOfCell(i));   // its own inverse
        s_engine->readSeqInfo(i, info);
        const bool play = i == u.st.current, queued = i == u.st.queued;
        const uint32_t fg = play ? C_DARK : info.used ? C_TEXT : C_LOW;
        if (play || info.used) rect(l, a.x1, y0 + a.y1, a.x2, y0 + a.y2, play ? C_SEQ : C_KEY, kRound);
        if (queued) frame(l, a.x1, y0 + a.y1, a.x2, y0 + a.y2, C_SEQ, kRound);
        else if (!play && !info.used) frame(l, a.x1, y0 + a.y1, a.x2, y0 + a.y2, C_LINE, kRound, 1);
        write(l, a.x1 + 8, y0 + a.y1, 20, 36, std::string(1, (char)('A' + i)), fg, &lv_font_montserrat_16);
        if (info.used) write(l, a.x1 + 24, y0 + a.y1, 46, 36, info.name[0] ? info.name : std::to_string(info.bars) + (info.bars == 1 ? " BAR" : " BARS"), fg, kSmall, LV_TEXT_ALIGN_RIGHT);
    }
    ChainStep steps[kChainMax];
    const uint8_t len = s_engine->readChain(steps);
    std::string t = len ? "" : "chain is empty: + CHAIN adds this sequence";
    for (uint8_t i = 0; i < len; ++i) {
        const bool cur = u.st.chainOn && i == u.st.chainPos;
        t += std::string(cur ? "[" : "") + (char)('A' + steps[i].seq) + "x" + std::to_string(steps[i].repeats) + (cur ? "]" : "") + "  ";
    }
    write(l, 6, y0 + 79, kW - 12, 20, t, u.st.chainOn ? C_SEQ : C_MUTED, kSmall);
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
                rect(l, a.x1, a.y1, a.x2, a.y2, on ? (i % 3 == 1 ? C_REC : C_ACCENT) : C_KEY, kRound);
                write(l, a.x1, a.y1, aw, ah, i % 3 == 1 ? "M" : "S", on ? C_DARK : C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
                continue;
            }
            drawStrip(l, a, t, v);
        } else if (u.page == kPageEq) {
            const int t = i / 3;
            const uint32_t c = u.st.mute[t] ? C_LOW : kTrackColor[t];
            if (i % 3 == 0) write(l, a.x1, y0, aw, 13, kTrackName[t], c, kSmall, LV_TEXT_ALIGN_CENTER);
            drawBar(l, a, v, c);
            write(l, a.x1 + 6, a.y1, 32, ah - 6, kEqLabel[eqBand(i)], C_MUTED, kSmall);
            write(l, a.x1 + 36, a.y1, aw - 42, ah - 6, (v.v > 0 ? "+" : "") + std::to_string(v.v), v.v ? C_TEXT : C_MUTED, kFont, LV_TEXT_ALIGN_RIGHT);
        } else if (u.page == kPagePads) {
            const int p = padOfCell(i);
            const bool sel = p == u.drumSel;
            drawBar(l, a, v, kDrumColor[p]);
            write(l, a.x1 + 5, a.y1, 50, ah - 5, padName(p), sel ? kDrumColor[p] : C_TEXT, kSmall);
            write(l, a.x1 + 53, a.y1, aw - 57, ah - 5, (v.lo < 0 && v.v > 0 ? "+" : "") + std::to_string(v.v), sel ? kDrumColor[p] : C_MUTED, kSmall, LV_TEXT_ALIGN_RIGHT);
        } else if (u.page == kPageMaster) {
            Value c = v;
            const bool middle = i >= kLow;    // 50 is nothing: shown as 0, out from the middle
            if (middle) c = {v.v - 50, -50, 50, 1};
            drawBar(l, a, c, u.meta.master.on ? (i == kPress ? C_ACCENT : C_MIX) : C_MUTED);
            write(l, a.x1 + 7, a.y1 + 3, aw - 14, 16, kKnobLabel[i], C_MUTED, kSmall);
            write(l, a.x1 + 7, a.y1 + 18, aw - 14, 22, (middle && c.v > 0 ? "+" : "") + std::to_string(c.v), u.meta.master.on ? C_TEXT : C_MUTED, &lv_font_montserrat_16);
        } else {
            const int fx = padOfCell(i);
            const bool on = s_player->master().fx() & (1u << fx);
            const uint32_t c = kFxColor[fx / 4];
            rect(l, a.x1, a.y1, a.x2, a.y2, on ? c : C_KEY, kRound);
            if (!on) rect(l, a.x1 + 6, a.y2 - 2, a.x2 - 6, a.y2 - 1, c);   // as Pitch's keys
            write(l, a.x1, a.y1, aw, ah, kFxLabel[fx], on ? C_DARK : C_TEXT, kSmall, LV_TEXT_ALIGN_CENTER);
        }
    }
}

void drawContent(lv_event_t* e) {
    lv_layer_t* l = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(lv_event_get_target_obj(e), &c);
    const Ui& u = *s_ui;
    if (editing()) drawEdit(l, c.y1);
    else if (toning()) drawTone(l, c.y1);
    else switch (u.tab) {
        case kTabDrums: drawLanes(l, c.y1); break;
        case kTabRec: drawRec(l, c.y1); break;
        case kTabSample:
            if (u.steps) drawLanes(l, c.y1);
            else drawWave(l, c.y1);
            break;
        case kTabBass:
        case kTabPitch: drawRoll(l, c.y1); break;
        case kTabSeq: drawSeq(l, c.y1); break;
        default: drawMix(l, c.y1); break;
    }
    if (u.focus.o == Obj::Item && u.focus.i < itemCount()) {
        const lv_area_t a = itemArea(u.focus.i);
        frame(l, a.x1, c.y1 + a.y1, a.x2, c.y1 + a.y2, u.edit ? C_ACCENT : 0xFFFFFF, kRound, u.edit ? 3 : 2);
    }
    if (u.st.countIn) {
        const int32_t x = kW / 2 - 34, y = c.y1 + (kContentH - 68) / 2;
        rect(l, x, y, x + 67, y + 67, C_REC, 34);
        write(l, x, y, 68, 68, std::to_string((u.st.countIn - 1) % 4 + 1), C_DARK, &lv_font_montserrat_24, LV_TEXT_ALIGN_CENTER);
    }
    if (!u.toast.empty()) {
        rect(l, 2, c.y2 - 25, kW - 3, c.y2 - 2, C_ACCENT, kRound);
        write(l, 8, c.y2 - 25, kW - 16, 24, u.toast, C_DARK, textW(u.toast, kFont) > kW - 16 ? kSmall : kFont);
    }
}

/// The step the playhead stands on, where the tab shows one; -1 not.
int headStep() {
    const Ui& u = *s_ui;
    if (!u.st.playing || u.st.countIn || trackOf(u.tab) < 0 || editing() || (u.tab == kTabSample && !u.steps)) return -1;
    const int at = u.step % steps() - stepsFirst();
    return at >= 0 && at < stepsShown() ? at : -1;
}

/// Moves when the content would be drawn differently, but for the playhead.
uint32_t contentKey() {
    const Ui& u = *s_ui;
    Hash h;
    h.add((uint32_t)u.tab << 8 | u.page);
    h.add(u.toast);
    h.add((uint32_t)u.focus.o << 16 | (uint32_t)u.focus.i << 8 | u.edit);
    h.add(u.st.edits);
    h.add((uint32_t)u.st.current << 8 | u.st.bars);
    h.add(u.view.padsRev);
    h.add(u.steps ? 1 + (uint32_t)u.cursor : 0);
    h.add(u.st.countIn);
    h.add((uint32_t)editing() << 1 | (uint32_t)toning());
    if (editing()) {
        const PadEdit e = editNow();
        h.add(1u + editReady());
        h.add(u.view.padSound.rev);
        h.add(e.start);
        h.add(e.end);
        h.add((uint32_t)e.reverse << 1 | e.norm);
        for (int i = 0; i < kEditValues; ++i) h.add((uint32_t)editValue(i).v);
    }
    if (toning()) {
        for (int8_t v : u.tone.v) h.add((uint8_t)v);
        h.add((uint32_t)u.toneAll << 1 | (uint32_t)u.toneWas);
        h.add(u.toneNew.own);
    }
    switch (u.tab) {
        case kTabDrums:
            h.add((uint32_t)u.drumSel);
            break;
        case kTabRec:
            h.add((uint32_t)(u.peak * 80.0f));
            h.add((uint32_t)u.recIn);
            h.add(u.recIn == RecIn::Recording ? (nowMs() - u.recStart) / 100 : 0);
            break;
        case kTabSample:
            h.add((uint32_t)u.sliceSel);
            h.add(u.view.sampleFrames);
            h.add(u.view.sampleName);
            h.add(u.view.sliceRev);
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
            h.add((uint32_t)u.trackSel);
            h.add((uint32_t)s_player->master().fx() << 1 | u.meta.master.on);
            break;
    }
    return h.k;
}

/* ── Drawing: the bars ─────────────────────────────────────────────────── */

std::string headName() {
    const Ui& u = *s_ui;
    const Worker::View& v = u.view;
    auto at = [](const SharedList& l, int i) { return i >= 0 && i < (int)l.size() ? l[(size_t)i].name : std::string("..."); };
    const std::string seq(1, seqLetter());       // whose sound it is
    if (editing()) return seq + "  " + (editTrack() == kSample ? "SLICE " + std::to_string(u.sliceSel + 1) : std::to_string(u.drumSel + 1) + ": " + padName(u.drumSel));
    if (toning()) return !u.toneAll && u.toneNew.own ? "FX " + seq + ", TURNED: " + sliceList(u.toneNew.own) : "FX " + seq + ": " + v.sampleName;
    if (u.steps) {
        const int row = rowSel();
        return u.tab == kTabDrums ? padName(row) : u.tab == kTabSample ? "SLICE " + std::to_string(row + 1) : noteName(rowId());
    }
    switch (u.tab) {
        case kTabDrums: return at(v.kits, v.kit) + (v.ownPads ? " +" : "");
        case kTabRec: return "RECORDER";
        case kTabSample: return v.hasSample ? v.sampleName : "PICK A FILE";
        case kTabBass: return at(v.basses, v.bass);
        case kTabPitch: return at(v.pitches, v.pitch);
        case kTabMix:
            if (u.page == kPagePads) return seq + "  PAD " + std::to_string(u.drumSel + 1) + ": " + padName(u.drumSel);
            if (u.page == kPageEq) return "EQ " + seq + ": " + kTrackName[u.trackSel];
            if (u.page == kPageMaster) return "MASTERING";
            if (u.page == kPageFx) return "HOLD A PAD";
            [[fallthrough]];
        default: return u.meta.name + (!u.adoptAt && saveKey() != u.savedKey ? " *" : "");
    }
}

std::string repeatText() {
    const Ui& u = *s_ui;
    if (!repeatShown()) return "LEN " + std::to_string(stepLenOf(stepEvent()));
    return kRepeatName[u.repeat];
}

std::string chipText() {
    const Ui& u = *s_ui;
    if (editing()) {
        if (!editCuts()) return LV_SYMBOL_PLAY;
        char b[24];
        std::snprintf(b, sizeof b, LV_SYMBOL_PLAY " %.2f s", (editEndMs(editNow()) - trimValue(kEdStart).v) / 1000.0);
        return b;
    }
    if (toning()) return LV_SYMBOL_PLAY " SLICE " + std::to_string(u.sliceSel + 1);
    if (u.steps) return "VEL " + std::to_string(valueOf({Obj::Chip, 0}).v);
    switch (u.tab) {
        case kTabDrums: return "SWING " + std::to_string(u.st.swing);
        case kTabRec: return recSrcName(u.recSrc);
        case kTabSample: return sliceCount() ? "CUT " + std::to_string(u.sliceSel + 1) : "";
        case kTabBass:
        case kTabPitch: return std::string("KEY ") + kNoteName[u.meta.root % 12];
        case kTabSeq: return "BARS " + std::to_string(u.st.bars);
        default:
            if (u.page == kPageTracks) return u.st.frozen[u.trackSel] ? "UNFREEZE" : "FREEZE";
            if (u.page == kPageEq) return "FLAT";
            if (u.page == kPagePads) return kPadParamLabel[u.padParam];
            if (u.page == kPageMaster) return u.meta.master.on ? "ON" : "OFF";
            return "AMOUNT " + std::to_string(u.fxAmount);
    }
}

bool barRecording() { return s_ui->st.rec >= 0 || s_ui->recIn == RecIn::Recording; }

/// The bar as Studio's: red while something records, mint otherwise.
uint32_t barColor() { return barRecording() ? C_REC : C_MINT; }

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
    // Studio's tiles, in Studio's places (transportbar_create()).
    auto bar = [&](int x, int cw, std::string t, Ref r, bool on = false) {
        Cell c = cell(x - 1, cw + 2, std::move(t), r, barColor(), C_DARK);
        c.on = on;
        z[kZTop].push_back(std::move(c));
    };
    char b[24];
    std::snprintf(b, sizeof b, "%.1f", (double)u.st.bpm);
    bar(2, 40, b, {Obj::Bpm, 0});
    const uint32_t beat = u.st.playing ? u.st.tick / kPpq : 0;
    std::snprintf(b, sizeof b, "SEQ\n%c %u.%u", 'A' + u.st.current, (unsigned)(beat / 4 + 1), (unsigned)(beat % 4 + 1));
    bar(44, 38, b, {Obj::Sequence, 0});
    bar(84, 38, "", {Obj::Menu, 0}, u.picker == Picker::Menu);
    bar(124, 38, "", {Obj::Rec, 0}, barRecording());
    bar(164, 38, "", {Obj::Undo, 0});
    bar(204, 38, "", {Obj::Play, 0}, u.st.playing);
    bar(244, 28, "", {Obj::Metro, 0}, u.metro.on);
    const bool plays = repeatPlace();            // the pads' tabs: note repeat beside the value
    const int nameW = plays ? 136 : 212, chipW = plays ? 92 : 108;
    z[kZHead].push_back(cell(0, nameW, headName(), {Obj::Name, 0}, C_KEY, acc, false, true));
    z[kZHead].push_back(cell(nameW, chipW, chipText(), {Obj::Chip, 0}));
    if (plays) {
        const bool shown = repeatShown(), on = shown && u.repeat;
        z[kZHead].push_back(cell(228, 92, repeatText(), {Obj::Repeat, 0}, on ? acc : C_KEY, on ? C_DARK : shown ? C_MUTED : C_TEXT));
    }
    const int keys = keyCount(u.tab);
    for (int at = 0; at < keys; ++at) {
        const uint8_t i = keyAt(u.tab, at);
        uint32_t back = C_KEY, fg = C_TEXT;
        const bool recKey = i == 0 && u.tab <= kTabPitch && !editing() && !toning();
        if (recKey) {
            const bool on = u.tab == kTabRec ? u.recIn == RecIn::Recording : u.st.rec == trackOf(u.tab);
            back = on ? C_REC : C_KEY;
            fg = on ? C_DARK : C_REC;
        }
        if (editing()) {
            const PadEdit e = editNow();
            if (i == kEdDone || (i == kEdReverse && e.reverse) || (i == kEdNorm && e.norm)) {
                back = acc;
                fg = C_DARK;
            } else if (i == kEdDelete) fg = C_REC;
        } else if (toning()) {
            if (i == kTnApply || (i == kTnWas && u.toneWas)) {
                back = acc;
                fg = C_DARK;
            }
        } else if ((u.tab == kTabMix && i == u.page) || (u.tab == kTabSeq && ((i == 1 && u.copyArmed) || (i == kSeqChain && u.st.chainOn))) ||
            (u.tab == kTabSample && ((i == kKeyHand && u.handCut) || (i == kKeyTone && toneOn()))) || (u.tab == kTabRec && ((i == kRecClean && u.micClean && u.recSrc == crosspad::RecInput::Mic) || i == (u.recPitch ? kRecPitch : kRecSlicer))) || (plays && i == kKeySteps && u.steps)) {
            back = acc;
            fg = C_DARK;
        }
        z[kZKeys].push_back(cell(at * kW / keys, (at + 1) * kW / keys - at * kW / keys, keyLabel(i), {Obj::Key, i}, back, fg));
    }
    for (uint8_t i = 0; i < kTabCount; ++i) {
        const int x = i * kW / kTabCount;
        const bool on = i == u.tab;
        z[kZTabs].push_back(cell(x, (i + 1) * kW / kTabCount - x, kTabLabel[i], {Obj::Tab, i}, on ? kTabAccent[i] : C_KEY, on ? C_DARK : kTabAccent[i], true));
    }
}

void drawZone(lv_event_t* e) {
    const Zone& z = *static_cast<const Zone*>(lv_event_get_user_data(e));
    lv_layer_t* l = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(lv_event_get_target_obj(e), &c);
    const int32_t y1 = c.y1 + 1, y2 = c.y2 - 2, h = y2 - y1 + 1;
    for (const Cell& x : z.cells) {
        const int32_t x1 = x.x + 2, x2 = x.x + x.w - 3, w = x2 - x1 + 1;
        const bool focus = x.ref == s_ui->focus, edit = focus && s_ui->edit;
        const uint32_t fg = edit ? C_DARK : x.fg;
        rect(l, x1, y1, x2, y2, edit ? C_ACCENT : x.bg, kRound);
        const size_t nl = x.text.find('\n');
        if (nl != std::string::npos) {
            write(l, x1, y1 + h / 2 - 13, w, 13, x.text.substr(0, nl), fg, kSmall, LV_TEXT_ALIGN_CENTER);
            write(l, x1, y1 + h / 2, w, 13, x.text.substr(nl + 1), fg, kSmall, LV_TEXT_ALIGN_CENTER);
        } else {
            const lv_font_t* f = x.small || textW(x.text, kFont) > w - 4 ? kSmall : kFont;
            const int32_t pad = x.left ? 8 : 0;
            write(l, x1 + pad, y1, w - 2 * pad, h, x.text, fg, x.left ? kFont : f, x.left ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER);
        }
        if (focus) frame(l, x1, y1, x2, y2, edit || x.bg != C_KEY ? 0xFFFFFF : C_ACCENT, kRound);
    }
}

/// The sign on a key of the bar, drawn as Studio draws it, round (@p x, @p y).
void drawSign(lv_layer_t* l, const Cell& c, int32_t x, int32_t y, uint32_t fg) {
    switch (c.ref.o) {
        case Obj::Menu:
            for (int i = 0; i < 4; ++i) {
                const int32_t sx = x - 10 + i % 2 * 12, sy = y - 10 + i / 2 * 12;
                frame(l, sx, sy, sx + 8, sy + 8, fg, 2);
            }
            break;
        case Obj::Rec:
            rect(l, x - 8, y - 8, x + 7, y + 7, C_DARK, 8);
            rect(l, x - 6, y - 6, x + 5, y + 5, c.on ? fg : C_REC, 6);
            break;
        case Obj::Undo:
            write(l, x - 18, y - 15, 36, 16, LV_SYMBOL_NEW_LINE, fg, kFont, LV_TEXT_ALIGN_CENTER);
            write(l, x - 18, y + 1, 36, 13, "UNDO", fg, kSmall, LV_TEXT_ALIGN_CENTER);
            break;
        case Obj::Play:
            if (c.on) rect(l, x - 6, y - 6, x + 6, y + 6, fg, 2);
            else {
                lv_draw_triangle_dsc_t d;
                lv_draw_triangle_dsc_init(&d);
                d.color = lv_color_hex(fg);      // its colour in LVGL 9.3
                d.opa = LV_OPA_COVER;
                d.p[0] = {(lv_value_precise_t)(x - 5), (lv_value_precise_t)(y - 8)};
                d.p[1] = {(lv_value_precise_t)(x + 9), (lv_value_precise_t)y};
                d.p[2] = {(lv_value_precise_t)(x - 5), (lv_value_precise_t)(y + 8)};
                lv_draw_triangle(l, &d);
            }
            break;
        default: {                               // the metronome: its case, the arm, the bob
            const int32_t gx = x - 8, gy = y - 9;
            line(l, gx + 5, gy + 1, gx + 1, gy + 17, fg);
            line(l, gx + 1, gy + 17, gx + 15, gy + 17, fg);
            line(l, gx + 15, gy + 17, gx + 11, gy + 1, fg);
            line(l, gx + 11, gy + 1, gx + 5, gy + 1, fg);
            line(l, gx + 8, gy + 13, gx + 12, gy + 4, fg);
            rect(l, gx + 6, gy + 11, gx + 9, gy + 14, fg, 2);
            break;
        }
    }
}

/// The load, the voices and the battery: Studio's last tile.
constexpr int32_t kMeterX = 274, kMeterW = 44;
constexpr int kVoiceMax = StudioSampler::kDrumVoices + StudioSampler::kSliceVoices + 2 * StudioSampler::kNoteVoices;

void drawMeter(lv_layer_t* l, int32_t y1, int32_t y2, uint32_t wash) {
    const Ui& u = *s_ui;
    constexpr int32_t x1 = kMeterX, w = kMeterW;
    rect(l, x1, y1, x1 + w - 1, y2, wash, kRound);
    const bool red = u.cpu >= 90, amber = !red && u.cpu >= 75;
    if (red || amber) rect(l, x1 + 1, y1 + 1, x1 + w - 2, y1 + 12, C_DARK, 3);
    write(l, x1 - 2, y1 + 1, w + 4, 12, u.cpu < 0 ? "VOICES" : "CPU " + std::to_string(u.cpu) + "%", red ? C_REC : amber ? C_AMBER : C_DARK, kSmall, LV_TEXT_ALIGN_CENTER);
    write(l, x1, y1 + 11, w, 15, std::to_string(u.voices) + "/" + std::to_string(kVoiceMax), C_DARK, kSmall, LV_TEXT_ALIGN_CENTER);
    const int pct = std::clamp<int>(crosspad_gui::platformStatus().batteryPct, 0, 100);
    const int32_t bx = x1 + 12, by = y2 - 9;
    frame(l, bx, by, bx + 17, by + 7, C_DARK, 2, 1);
    rect(l, bx + 18, by + 2, bx + 19, by + 5, C_DARK);
    rect(l, bx + 2, by + 2, bx + 2 + 13 * pct / 100, by + 5, pct < 15 ? C_REC : C_DARK);
}

/// The transport bar: Studio's, tile for tile.
void drawTop(lv_event_t* e) {
    const Zone& z = *static_cast<const Zone*>(lv_event_get_user_data(e));
    lv_layer_t* l = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(lv_event_get_target_obj(e), &c);
    const uint32_t back = barColor(), wash = mixed(back, C_DARK, 36);
    const int32_t y1 = c.y1 + 2, y2 = c.y1 + 37;
    rect(l, 0, c.y1, kW - 1, c.y2, back);
    for (const Cell& x : z.cells) {
        const int32_t x1 = x.x + 1, x2 = x.x + x.w - 2, w = x2 - x1 + 1;
        const bool focus = x.ref == s_ui->focus, ink = x.on || (focus && s_ui->edit);
        const uint32_t fg = ink ? back : C_DARK;
        rect(l, x1, y1, x2, y2, ink ? C_DARK : wash, kRound);
        if (x.ref.o == Obj::Bpm || x.ref.o == Obj::Sequence) {
            const size_t nl = x.text.find('\n');
            const bool pos = nl != std::string::npos;
            const std::string value = pos ? x.text.substr(nl + 1) : x.text;
            write(l, x1, y1 + 4, w, 12, pos ? x.text.substr(0, nl) : "BPM", fg, kSmall, LV_TEXT_ALIGN_CENTER);
            write(l, x1, y1 + 15, w, 17, value, fg, textW(value, kFont) > w ? kSmall : kFont, LV_TEXT_ALIGN_CENTER);
        } else {
            drawSign(l, x, x1 + w / 2, (y1 + y2 + 1) / 2, fg);
        }
        if (focus) frame(l, x1, y1, x2, y2, ink ? 0xFFFFFF : C_DARK, kRound);
    }
    drawMeter(l, y1, y2, wash);
}

/* ── Drawing: a list or a question, over the whole screen ─────────────── */

constexpr int kRows = 6;
constexpr int32_t kRowH = 29, kListY = 28, kFootY = 202;

/// A list's colour: its sounds', as in Studio's kit browser.
uint32_t pickMark() {
    switch (s_ui->picker) {
        case Picker::Kit: return C_DRUMS;
        case Picker::Bass: return C_BASS;
        case Picker::Pitch: return C_PITCH;
        case Picker::Sample: return C_SAMPLE;
        case Picker::Browse: return kTrackColor[s_ui->browseFor];
        case Picker::Clear: return C_REC;
        default: return C_ACCENT;
    }
}

int firstRow() { return std::clamp(s_ui->pickSel - 2, 0, std::max(0, pickCount() - kRows)); }

void drawOverlay(lv_event_t* e) {
    lv_layer_t* l = lv_event_get_layer(e);
    const Ui& u = *s_ui;
    rect(l, 0, 0, kW - 1, 239, C_BG);
    auto foot = [&](int n, int i, const char* t, uint32_t back = C_KEY, uint32_t fg = C_TEXT) {
        const int32_t fw = kW / n;
        rect(l, i * fw + 2, kFootY + 3, i * fw + fw - 3, 237, back, kRound);
        write(l, i * fw + 4, kFootY + 3, fw - 8, 35, t, fg, kFont, LV_TEXT_ALIGN_CENTER);
    };
    if (u.confirm != Confirm::None) {
        const bool fresh = u.confirm == Confirm::NewBeat;
        rect(l, 12, 28, kW - 13, 150, C_KEY, 8);
        write(l, 0, 40, kW, 30, fresh ? "NEW BEAT?" : "LEAVE BEAT FLOW?", C_TEXT, &lv_font_montserrat_16, LV_TEXT_ALIGN_CENTER);
        write(l, 0, 84, kW, 24, "This beat stays on the card.", C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
        write(l, 0, 108, kW, 24, fresh ? "The kit and instruments stay." : "You go back to CrossPad Studio.", C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
        foot(2, 0, "NO");
        foot(2, 1, "YES", C_ACCENT, C_DARK);
        return;
    }
    static const char* const kTitle[] = {"", "KIT", "808 AND BASS", "PITCH PLAY", "SLICER: KITS AND TAKES", "", "BEATS", "MENU", "CLEAR", "METRONOME"};
    const int n = pickCount(), first = firstRow();
    std::string title = kTitle[(int)u.picker];
    if (u.picker == Picker::Browse) title = u.browseFor == kSample ? "SAMPLE FOR SLICER" : u.browseFor == kBass ? "SAMPLE FOR 808" : u.browseFor == kPitch ? "SAMPLE FOR PITCH" : "PAD " + std::to_string(u.drumSel + 1) + ": " + padName(u.drumSel);
    write(l, 8, 0, 230, 28, title, pickMark(), &lv_font_montserrat_16);
    if (u.picker == Picker::Menu && u.view.psramFree) {
        char b[32];
        std::snprintf(b, sizeof b, "MEMORY: %.1f MB FREE", u.view.psramFree / 1048576.0);
        write(l, 90, 0, 150, 28, b, C_MUTED, kSmall);
    }
    if (n) write(l, 240, 0, 72, 28, std::to_string(u.pickSel + 1) + " / " + std::to_string(n), C_MUTED, kSmall, LV_TEXT_ALIGN_RIGHT);
    if (!n || (u.picker == Picker::Browse && n == browseFirst()))
        write(l, 0, 90, kW, 30, u.picker == Picker::Browse && !browseReady() ? "reading the card..." : "nothing here on the card", C_MUTED, kFont, LV_TEXT_ALIGN_CENTER);
    for (int r = 0; r < kRows && first + r < n; ++r) {
        const bool sel = first + r == u.pickSel;
        const int32_t y = kListY + r * kRowH;
        // As Studio's lists: a rounded row, a lime mark on its left, a lime ring on the chosen.
        rect(l, 2, y, kW - 3, y + kRowH - 3, C_KEY, kRound);
        rect(l, 5, y + 6, 7, y + kRowH - 9, pickMark(), 1);
        if (sel) frame(l, 2, y, kW - 3, y + kRowH - 3, C_ACCENT, kRound);
        write(l, 14, y, kW - 26, kRowH - 2, pickText(first + r), sel && s_settingEdit ? C_ACCENT : C_TEXT);
    }
    foot(4, 0, LV_SYMBOL_UP);
    foot(4, 1, LV_SYMBOL_DOWN);
    foot(4, 2, "CLOSE");
    if (u.picker == Picker::Browse && !u.toast.empty()) {     // how the load went: the list stays open
        rect(l, 2, kFootY - 24, kW - 3, kFootY - 1, C_ACCENT, kRound);
        write(l, 8, kFootY - 24, kW - 16, 23, u.toast, C_DARK, textW(u.toast, kFont) > kW - 16 ? kSmall : kFont);
    }
    const ListEntry* at = u.picker == Picker::Browse ? browseEntry(u.pickSel) : nullptr;
    foot(4, 3, u.picker == Picker::Metro ? "CHANGE" : (u.picker == Picker::Browse && (!at || at->dir)) ? "OPEN" : u.picker == Picker::Menu ? "OK" : u.picker == Picker::Clear ? "CLEAR" : "LOAD", C_ACCENT, C_DARK);
}

uint32_t overlayKey() {
    const Ui& u = *s_ui;
    Hash h;
    h.add((uint32_t)u.picker << 8 | (uint32_t)u.confirm);
    h.add((uint32_t)u.pickSel);
    h.add(u.view.listsRev);
    if (u.picker == Picker::Menu) {
        h.add(u.view.psramFree / 104858);        // a tenth of a MB, as it is written
        for (int i = 0; i < kSettingRows; ++i) h.add(settingText(i));
    }
    if (u.picker == Picker::Metro)
        for (int i = 0; i < kMetroRows; ++i) h.add(metroText(i));
    if (u.picker == Picker::Browse) {
        h.add(u.way.back().path);
        h.add(u.view.browseRev);
        h.add((uint32_t)u.drumSel);
        h.add(u.view.padsRev);
        h.add(u.toast);
    }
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
        if (u.picker == Picker::Menu || u.picker == Picker::Metro) pickChosen(i);
    }
}

/* ── Touch ─────────────────────────────────────────────────────────────── */

bool inside(const lv_area_t& a, int32_t x, int32_t y) { return x >= a.x1 && x <= a.x2 + 1 && y >= a.y1 && y <= a.y2 + 1; }

/// A finger lands on @p r: a value is taken hold of, anything else acts at once.
void touch(Ref r, lv_point_t p) {
    Ui& u = *s_ui;
    const bool same = u.focus == r;
    if (!same) u.edit = false;
    u.fine = u.waveDrag = false;
    u.focus = r;
    if (r.o == Obj::Item && u.tab == kTabMix && u.page == kPageEq) u.trackSel = r.i / kEqBands;
    const Value v = valueOf(r);
    if (v.ok()) {
        u.dragMoved = false;
        u.drag = r;
        u.dragging = true;
        u.dragX = p.x;
        u.dragY = p.y;
        u.dragFrom = v.v;
        if (r.o == Obj::Repeat && repeatShown()) {   // at once; a slide then chooses the rate
            toggleRepeat();
            u.repTouchedOn = u.repeat != 0;
            u.repHits = u.padHits;
        } else if (r.o != Obj::Item) u.edit = same ? !u.edit : true;   // then the encoder has it
        return;
    }
    act(r);
}

/// STEPS: a touch moves the cursor there, one more sets the step -- as a list's row is taken.
void touchStep(int32_t x, int32_t y) {
    Ui& u = *s_ui;
    u.edit = false;
    u.focus = {Obj::Key, kKeySteps};
    int row = rowSel();
    const bool notes = isMelodic((uint8_t)trackOf(u.tab));
    if (notes) {
        const int s0 = scaleSteps(u.meta.scale), rh = kContentH / (s0 + 1), deg = std::max(0, s0 - (int)y / rh);
        if (deg != (row == s0 ? s0 : row % s0)) row = deg;
    } else {
        const Lane& l = s_lanes[std::min<int>(3, y / 25)];
        if (l.all) return;               // the slices have their own tab
        if (l.track == kSample && l.id >= sliceCount()) return;
        row = l.id;
    }
    const int32_t names = notes ? kRollNameW : kLaneNameW;
    const int at = x < names ? u.cursor : stepsFirst() + std::min<int>(kStepPage - 1, (x - names) / ((kW - names) / kStepPage));
    const bool same = row == rowSel() && at == u.cursor;
    rowSel() = row;
    u.cursor = at;
    if (same && x >= names) toggleStep();
}

void onTouch(lv_event_t* e) {
    Ui& u = *s_ui;
    const lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (code == LV_EVENT_PRESSED) {
        u.dragging = false;
        u.metroHeld = 0;
        if (overlayOpen()) { touchOverlay(p.x, p.y); return; }
        if (p.y >= kContentY && p.y < kContentY + kContentH) {
            const int32_t y = p.y - kContentY;
            if (u.steps) { touchStep(p.x, y); return; }
            if (editing() && y >= kEditWaveY) {          // the nearer of the two lines, to slide; let go at once, the pad is heard
                if (!editCuts()) return;
                const int32_t x1 = editX(trimValue(kEdStart).v), x2 = editX(editEndMs(editNow()));
                const Ref r{Obj::Key, (uint8_t)(std::abs(p.x - x1) <= std::abs(p.x - x2) ? kEdStart : kEdEnd)};
                u.focus = r;
                touch(r, p);
                u.edit = false;
                u.waveDrag = true;
                return;
            }
            if (u.tab == kTabSample && sliceCount() && !u.handCut && !editing() && !toning()) {   // the slice under the finger, heard
                const uint32_t f = (uint32_t)((uint64_t)u.view.sampleFrames * p.x / kW);
                for (int i = 0; i < sliceCount(); ++i)
                    if (f >= u.view.slices.start[i] && f < u.view.slices.endOf(i)) u.sliceSel = i;
                u.focus = {Obj::Item, 0};
                s_engine->pushHit(Hit{kSample, (uint8_t)u.sliceSel, 110});
                return;
            }
            for (int i = 0; i < itemCount(); ++i) {
                lv_area_t a = itemArea(i);
                if (u.tab == kTabDrums && !editing()) a.x2 = kW - 1;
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
                touch(r, p);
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
                if (r.o == Obj::Metro) u.metroHeld = nowMs();
                touch(r, p);
                return;
            }
        }
        return;
    }
    if (code == LV_EVENT_PRESSING && u.metroHeld && nowMs() - u.metroHeld >= kHoldMs) {
        u.metroHeld = 0;
        act({Obj::Metro, 0});            // it stays as it was before the finger
        openPicker(Picker::Metro);
        return;
    }
    if (code == LV_EVENT_PRESSING && u.dragging) {
        const bool fader = u.drag.o == Obj::Item && u.tab == kTabMix && u.page == kPageTracks;   // up is louder
        const int32_t dx = fader ? u.dragY - p.y : p.x - u.dragX;
        const Value v = valueOf(u.drag);
        if (std::abs(dx) < 6 || !v.ok() || (v.lo == -1 && v.hi == 1)) return;
        const int32_t span = fader ? 80 : u.waveDrag ? kW : 160;
        u.dragMoved = true;
        if (u.drag.o == Obj::Repeat) u.edit = true;
        setValue(u.drag, u.dragFrom + (int)(dx * (v.hi - v.lo) / span));
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        u.metroHeld = 0;
        // REP held down while pads were played: on for as long as the finger was there.
        if (u.dragging && !u.dragMoved && u.drag.o == Obj::Repeat && repeatShown() && u.repTouchedOn && u.repeat && u.padHits != u.repHits)
            toggleRepeat();
        if (code == LV_EVENT_RELEASED && u.waveDrag && u.dragging && !u.dragMoved) hearEdit();
        u.dragging = u.waveDrag = false;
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
        toast("stop the recording first");
        return;
    }
    if (t == u.tab) {
        if (editing()) togglePadEdit();
        if (toning()) closeTone(false);
        u.focus = {Obj::Key, 0};
        return;
    }
    if (u.handCut) startHandCut();
    if (toning()) closeTone(false);
    // The input is held only while REC is on screen, the effects only while theirs is.
    if (u.tab == kTabRec && tools()) tools()->releaseInput();
    u.tab = t;
    if (trackOf(t) >= 0) u.recTrack = (uint8_t)trackOf(t);
    u.edit = false;
    u.steps = u.padEdit = u.fine = false;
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
    Hash top;
    top.add(barColor());
    Hash meter;
    meter.add((uint32_t)s_ui->cpu);
    meter.add((uint32_t)s_ui->voices);
    meter.add((uint32_t)crosspad_gui::platformStatus().batteryPct.load());
    for (int z = 0; z < kZones; ++z) {
        Zone& zn = s_zone[z];
        lv_area_t at;
        lv_obj_get_coords(zn.obj, &at);
        const uint32_t key = z == kZTop ? top.k : 0;
        const bool whole = key != zn.key || zn.keys.size() != next[z].size();
        zn.key = key;
        zn.keys.resize(next[z].size());
        for (size_t i = 0; i < next[z].size(); ++i) {
            const Cell& c = next[z][i];
            Hash h;
            h.add(c.text);
            h.add(c.bg);
            h.add(c.fg);
            h.add(c.on);
            h.add(c.ref == s_ui->focus ? 1 + s_ui->edit : 0);
            if (h.k == zn.keys[i]) continue;
            zn.keys[i] = h.k;
            if (whole) continue;
            lv_area_t a = {at.x1 + c.x, at.y1, at.x1 + c.x + c.w - 1, at.y2};
            lv_obj_invalidate_area(zn.obj, &a);
        }
        zn.cells.swap(next[z]);
        if (whole) lv_obj_invalidate(zn.obj);
        if (z == kZTop && meter.k != s_meterKey) {
            s_meterKey = meter.k;
            lv_area_t a = {at.x1 + kMeterX, at.y1, at.x1 + kMeterX + kMeterW - 1, at.y2};
            lv_obj_invalidate_area(zn.obj, &a);
        }
    }
    if (s_ui->tab == kTabDrums || (s_ui->tab == kTabSample && s_ui->steps)) chooseLanes();
    const uint32_t k = contentKey();
    if (k != s_contentKey) {
        s_contentKey = k;
        lv_obj_invalidate(s_content);
    }
    const int head = headStep();
    if (head != s_head) {        // the column it left and the one it is on
        const int32_t names = isMelodic((uint8_t)trackOf(s_ui->tab)) ? kRollNameW : kLaneNameW, cw = (kW - names) / stepsShown();
        for (int at : {s_head, head}) {
            if (at < 0) continue;
            lv_area_t a = {names + at * cw, kContentY, names + at * cw + cw - 1, kContentY + kContentH - 1};
            lv_obj_invalidate_area(s_content, &a);
        }
        s_head = head;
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
            loadBeat(std::move(u.view.opened));
            u.loadingRev = u.view.openedRev;
            u.meta = *u.view.openedMeta;
            u.heldSeq = 0;
            for (int q = 0; q < kSeqs; ++q) u.editMask[q] = u.sliceMask[q] = 0;
            u.cutsRevSeen = u.view.cutsRev;
            std::copy(u.view.padRev, u.view.padRev + kPads, u.padRevSeen);
            applyKey();
            applyLevels();
            u.sliceSel = 0;
            u.adoptAt = now + 500;
        }
        u.view.opened.reset();                   // held in u.loading alone
        u.view.openedMeta.reset();
        if (u.cutsRevSeen != u.view.cutsRev) {   // other cuts: the slices' edits were of those before
            u.cutsRevSeen = u.view.cutsRev;
            for (int q = 0; q < kSeqs; ++q) {
                std::fill(u.meta.sound[q].slice, u.meta.sound[q].slice + kPads, SliceEdit{});
                u.sliceMask[q] = 0;
            }
            if (toning()) closeTone(false);
        }
        for (int p = 0; p < kPads; ++p) {        // another sound on a pad: the edit was of the one before
            if (u.padRevSeen[p] == u.view.padRev[p]) continue;
            u.padRevSeen[p] = u.view.padRev[p];
            for (int q = 0; q < kSeqs; ++q) {
                u.meta.sound[q].edit[p] = PadEdit{};
                u.editMask[q] &= (uint16_t)~(1u << p);
            }
        }
        // The first lists: a name no beat has, until a beat is opened over it.
        if (!listsBefore && u.view.listsReady && !u.view.openedRev) freshName();
        if (u.view.messageRev != msgBefore && !u.view.message.empty()) toast(u.view.message.c_str());
    }
    // EDIT: what was turned is told once it rests, and the pad chosen is looked into.
    for (uint8_t q = 0; q < kSeqs && now - u.editAt >= 150; ++q) {
        for (uint8_t p = 0; p < kPads; ++p) {
            if (u.editMask[q] & (1u << p)) s_worker->editPad(q, p, u.padRevSeen[p], u.meta.sound[q].edit[p]);
            if (u.sliceMask[q] & (1u << p)) s_worker->editSlice(q, p, u.cutsRevSeen, u.meta.sound[q].slice[p]);
        }
        u.editMask[q] = u.sliceMask[q] = 0;
    }
    if (u.sampleRevSeen != u.view.sampleRev || !sliceCount()) {   // another sample, or none: its pages close
        u.sampleRevSeen = u.view.sampleRev;
        if (toning()) closeTone(false);
        if (editing() && u.tab == kTabSample) togglePadEdit();
    }
    if (u.sliceSel >= std::max(1, sliceCount()) && !u.handCut) u.sliceSel = 0;
    if (editing() && (u.askedPad != rowSel() || u.askedSeq != seqOn() || u.askedRev != editRev())) {
        u.askedPad = rowSel();
        u.askedRev = editRev();
        u.askedSeq = seqOn();
        s_worker->inspect(seqOn(), editTrack(), (uint8_t)rowSel());
    }
    // FX: a knob at rest is heard; with the beat playing the slice sounds in its turn.
    if (toning()) followTone();
    sendSpace();
    s_player->setAudition(editing() || toning() ? u.heldSeq : -1);
    if (toning() && u.toneAt && now - u.toneAt >= kToneRestMs) {
        hearTone();
        u.toneHear = u.toneHear && !u.st.playing;
    }
    if (u.trialSeen != u.view.trial.rev) {
        u.trialSeen = u.view.trial.rev;
        if (toning() && u.toneHear) hearTone();
    }
    if (u.view.browseRev != u.browseSeen) {
        u.browseSeen = u.view.browseRev;
        if (u.picker == Picker::Browse) {
            u.pickSel = std::clamp(u.pickSel, 0, std::max(0, pickCount() - 1));
            u.pickAt = now;                // a file it opens on is heard as well
        }
    }
    if (!u.view.busy.empty()) {
        u.toast = u.view.busy + (u.view.progress ? "... " + std::to_string(u.view.progress) + "%" : "...");
        u.toastUntil = now + 300;
    }
    if (u.toastUntil && (int32_t)(now - u.toastUntil) >= 0) {
        u.toastUntil = 0;
        u.toast.clear();
    }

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
    if (u.loadingRev && (int32_t)(u.st.loads - u.loadsAsked) >= 0) {   // read: the memory of the beat opened goes back
        u.loading.clear();
        s_worker->beatTaken(u.loadingRev);
        u.loadingRev = 0;
    }
    if (u.st.gen != u.seqGen || u.st.current != u.seqCur) {
        s_engine->readSeq(u.st.current, *s_seq);
        u.seqGen = u.st.gen;
        u.seqCur = u.st.current;
        if (u.cursor >= steps()) u.cursor %= steps();
    }
    if (u.steps && u.tab == kTabSample && !sliceCount()) toggleSteps();
    u.step = (uint16_t)(u.st.tick / (kPpq / 4));
    if (now - u.meterAt >= 500) {
        u.meterAt = now;
        const crosspad_gui::DspLoad load = crosspad_gui::getGuiPlatform().getDspLoad();
        u.cpu = !load.measured ? -1 : u.cpu < 0 ? load.avgPct : (u.cpu * 3 + load.avgPct + 2) / 4;
        u.voices = s_player->sampler().active();
    }
    // The sample played out: what was cut is what there is.
    if (u.handCut && now - u.handAt > 300 && !s_player->sampler().wholeBusy()) startHandCut();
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
            s_worker->releaseFrozen(u.frozenHeld[t]);   // thawed: an edit, a load, UNFREEZE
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
        s_player = new BeatPlayer(*s_engine, true);
        if (!s_player->master().enableFx()) std::printf("[BeatFlow] no memory for the stutters and echoes\n");
        if (!s_player->enableSpace()) std::printf("[BeatFlow] no memory for SPACE\n");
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
    cmd(CmdType::Repeat, kRepeatTicks[u.repeat]);
    loadMetro();
    setMetro(false, false);
    s_engine->readSeq(0, *s_seq);

    s_screen = lv_obj_create(parent);
    lv_obj_remove_style_all(s_screen);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_screen, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    s_zone[kZTop].obj = zone(s_screen, 0, kTopH, drawTop, &s_zone[kZTop]);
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
    if (toning()) closeTone(false);
    s_ui->tab = kTabDrums;
    s_ui->steps = false;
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
    s_contentKey = s_overlayKey = s_meterKey = 0;
    s_head = -1;
    if (root) lv_obj_delete_async(root);
}

} // namespace

REGISTER_APP_PL(BeatFlow, nullptr, crosspad_gui::resolveAppIcon("beatflow.png"), lv_CreateBeatFlow, lv_DestroyBeatFlow,
                nullptr, nullptr, nullptr, 0, kPadLogicName)

#endif // USE_LVGL
