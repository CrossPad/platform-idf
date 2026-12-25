// SPDX-License-Identifier: GPL-3.0-or-later
#include "BeatFlowWorker.hpp"

#include "beatflow/Export.hpp"
#include "beatflow/WavLoad.hpp"

#include <crosspad/instrument/IInstrumentHost.hpp>
#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitFolders.hpp>
#include <crosspad/kit/KitInfo.hpp>
#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/platform/IFileSystem.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/sampler/SamplerKit.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#if defined(ESP_PLATFORM)
  #include <esp_heap_caps.h>
  #include <freertos/FreeRTOS.h>
  #include <freertos/idf_additions.h>
  #include <freertos/semphr.h>
  #include <freertos/task.h>
#else
  #include "FreeRTOS.h"
  #include "semphr.h"
  #include "task.h"
#endif

namespace beatflow {

namespace {

constexpr const char* kInstrumentsDir = "/crosspad/pitchplay";   // Pitch Play's library
constexpr uint32_t kStackBytes = 16384;
constexpr uint32_t kMaxDrumFrames = 10 * 48000;     // a pad's sample: 10 s at most
constexpr uint32_t kMaxZoneFrames = 8 * 48000;      // an instrument's zone: 8 s
constexpr uint32_t kMaxSampleFrames = 20 * 44100;   // the SAMPLE: 20 s (3.5 MB stereo)
constexpr uint8_t  kDefaultRoot = 36;               // SINE 808's note: C1
constexpr size_t   kUiReserve = 512 * 1024;         // PSRAM left to the screen whatever loads

enum : uint32_t {
    kJobScan = 1u << 0, kJobKit = 1u << 1, kJobBass = 1u << 2, kJobSample = 1u << 3, kJobChop = 1u << 4,
    kJobCut = 1u << 5, kJobClear = 1u << 6, kJobSave = 1u << 7, kJobOpen = 1u << 8, kJobExport = 1u << 9,
    kJobFreeze = 1u << 10, kJobRelease = 1u << 11, kJobPitch = 1u << 12, kJobPad = 1u << 13,
    kJobHand = 1u << 14,
};

void* psramAlloc(size_t n) {
#if defined(ESP_PLATFORM)
    /* A sound too many is left out, not taken from the screen: LVGL lives in
     * the same memory and a failed allocation there is a panic. */
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < n + kUiReserve) return nullptr;
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::malloc(n);
#endif
}
void psramFree(void* p) {
#if defined(ESP_PLATFORM)
    heap_caps_free(p);
#else
    std::free(p);
#endif
}
const Allocator kPsram{psramAlloc, psramFree};

uint32_t psramFreeBytes() {
#if defined(ESP_PLATFORM)
    return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#else
    return 0;
#endif
}

std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

std::string baseName(const std::string& path) {
    const size_t slash = path.rfind('/');
    std::string n = slash == std::string::npos ? path : path.substr(slash + 1);
    const size_t dot = n.rfind('.');
    if (dot != std::string::npos && dot > 0) n.resize(dot);
    return n;
}

bool readText(const std::string& path, std::string& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[1024];
    size_t n;
    out.clear();
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

bool writeText(const std::string& path, const std::string& text) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = std::fclose(f) == 0 && ok;
    return ok;
}

/// A file of a beat, or the one it replaced when a save was cut short.
std::string beatFile(const std::string& path) {
    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    return !fs.exists(path.c_str()) && fs.exists((path + ".bak").c_str()) ? path + ".bak" : path;
}

std::string padFile(const std::string& folder, int pad) {
    char n[24];
    std::snprintf(n, sizeof n, "/pad_%02d.wav", pad + 1);
    return folder + n;
}

/// @p path.part in @p path's place, which stays as .bak until it is there.
bool swapIn(const std::string& path) {
    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    const std::string bak = path + ".bak";
    if (fs.exists(path.c_str())) {
        fs.remove(bak.c_str());
        fs.rename(path.c_str(), bak.c_str());
    }
    return fs.rename((path + ".part").c_str(), path.c_str());
}

/* A loop's crossfade written into the sample: the frames before its end
 * become the frames before its start, so going round has no seam. */
void bakeLoopFade(SampleBuf& b, uint32_t start, uint32_t end, uint32_t fade) {
    fade = std::min({fade, start, end - start});
    const uint32_t ch = b.channels == 2 ? 2 : 1;
    for (uint32_t i = 0; i < fade; ++i) {
        const float w = (float)(i + 1) / (float)fade;
        for (uint32_t c = 0; c < ch; ++c) {
            int16_t& to = b.data[(size_t)(end - fade + i) * ch + c];
            const int16_t from = b.data[(size_t)(start - fade + i) * ch + c];
            to = (int16_t)((float)to * (1.0f - w) + (float)from * w);
        }
    }
}

/* The 808 when the card has none: a sine that drops an octave into its
 * note, two seconds long -- an 808 of sorts, rooted on C1. */
bool synth808(SampleBuf& out) {
    const uint32_t rate = 44100, frames = rate * 2;
    auto* d = static_cast<int16_t*>(psramAlloc(frames * sizeof(int16_t)));
    if (!d) return false;
    const double f0 = 440.0 * std::pow(2.0, (kDefaultRoot - 69) / 12.0);
    double phase = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        const double f = f0 * (1.0 + 1.0 * std::exp(-t * 30.0));
        phase += f / rate;
        const double env = std::min(1.0, t * 400.0) * std::exp(-t * 1.6);
        d[i] = (int16_t)(std::sin(6.283185307 * phase) * env * 26000.0);
    }
    out.data = d;
    out.frames = frames;
    out.channels = 1;
    out.rate = rate;
    return true;
}

} // namespace

// ── the task ─────────────────────────────────────────────────────────────

bool Worker::start(BeatPlayer& player) {
    if (task_) return true;
    player_ = &player;
    lock_ = xSemaphoreCreateMutex();
    if (!lock_) return false;
    TaskHandle_t t = nullptr;
#if defined(ESP_PLATFORM)
    /* PSRAM stack: the card's reads bounce through the driver's own buffer. */
    const BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(taskEntry, "bf_work", kStackBytes, this, 2, &t, 0,
                                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(taskEntry, "bf_work", kStackBytes / sizeof(StackType_t), this, 2, &t);
#endif
    if (ok != pdPASS) return false;
    task_ = t;
    return true;
}

void Worker::taskEntry(void* self) { static_cast<Worker*>(self)->run(); }

void Worker::post(uint32_t bit) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    pending_ |= bit;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    if (task_) xTaskNotifyGive((TaskHandle_t)task_);
}

void Worker::scanLists() { post(kJobScan); }

void Worker::loadKit(int index) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqKit_ = index;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobKit);
}

void Worker::loadPad(uint8_t pad, const std::string& path, bool take) {
    if (pad >= SoundSet::kSounds || path.empty()) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqPads_.push_back(PadJob{pad, path, take});
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobPad);
}

void Worker::setCuts(const Slices& cuts) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqCuts_ = cuts;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobHand);
}

void Worker::loadInstrument(uint8_t track, int index) {
    if (!isMelodic(track)) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    (track == kBass ? reqBass_ : reqPitch_) = index;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(track == kBass ? kJobBass : kJobPitch);
}

void Worker::loadSample(const std::string& path) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqSample_ = path;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobSample);
}

void Worker::rechop(ChopMode mode) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqChop_ = mode;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobChop);
}

void Worker::moveCut(int slice, int32_t frames) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (reqSlice_ != slice) reqCutFrames_ = 0;
    reqSlice_ = slice;
    reqCutFrames_ += frames;   // turns made while it was busy add up
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobCut);
}

void Worker::clearSample() { post(kJobClear); }

void Worker::save(const BeatMeta& meta, bool quiet) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqMeta_ = meta;
    reqQuiet_ = quiet;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobSave);
}

void Worker::openBeat(const std::string& folder) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqFolder_ = folder;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobOpen);
}

void Worker::exportBeat(const BeatMeta& meta, uint8_t seq) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqMeta_ = meta;
    reqSeq_ = seq;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobExport);
}

void Worker::freeze(uint8_t track, uint8_t seq, const PadMix (&pads)[kPads]) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    for (int p = 0; p < kPads; ++p) reqMix_[p] = pads[p];
    reqFreezeTrack_ = track;
    reqFreezeSeq_ = seq;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobFreeze);
}

void Worker::releaseFrozen(const FrozenAudio* f) {
    if (!f) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    for (auto& r : retired_)
        if (!r) { r = f; break; }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobRelease);
}

bool Worker::view(uint32_t rev, View& out) {
    if (!lock_) return false;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    const bool moved = view_.rev != rev;
    if (moved) {
        const uint32_t haveLists = out.listsRev;
        std::vector<ListEntry> kits, basses, pitches, samples, beats;
        if (haveLists == view_.listsRev) {   // keep the copies already there
            kits.swap(out.kits);
            basses.swap(out.basses);
            pitches.swap(out.pitches);
            samples.swap(out.samples);
            beats.swap(out.beats);
        }
        View& v = view_;
        out.rev = v.rev;
        out.listsRev = v.listsRev;
        out.listsReady = v.listsReady;
        if (haveLists == v.listsRev) {
            out.kits.swap(kits);
            out.basses.swap(basses);
            out.pitches.swap(pitches);
            out.samples.swap(samples);
            out.beats.swap(beats);
        } else {
            out.kits = v.kits;
            out.basses = v.basses;
            out.pitches = v.pitches;
            out.samples = v.samples;
            out.beats = v.beats;
        }
        out.kit = v.kit;
        out.bass = v.bass;
        out.pitch = v.pitch;
        out.kitName = v.kitName;
        out.ownPads = v.ownPads;
        for (int p = 0; p < kPads; ++p) out.padName[p] = v.padName[p];
        out.padsRev = v.padsRev;
        out.sampleName = v.sampleName;
        out.hasSample = v.hasSample;
        out.sampleSeconds = v.sampleSeconds;
        out.chopMode = v.chopMode;
        out.slices = v.slices;
        std::memcpy(out.wave, v.wave, sizeof out.wave);
        out.sampleFrames = v.sampleFrames;
        out.busy = v.busy;
        out.progress = v.progress;
        out.message = v.message;
        out.messageRev = v.messageRev;
        out.psramFree = v.psramFree;
        out.openedRev = v.openedRev;
        out.opened = v.opened;
        out.openedMeta = v.openedMeta;
        out.folder = v.folder;
        out.saveRev = v.saveRev;
        out.saveOk = v.saveOk;
        out.frozenRev = v.frozenRev;
        out.frozen = v.frozen;
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    return moved;
}

void Worker::touch() {
    view_.psramFree = psramFreeBytes();
    ++view_.rev;
}

void Worker::setBusy(const char* what) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.busy = what;
    view_.progress = 0;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

void Worker::done(const std::string& message) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.busy.clear();
    view_.progress = 0;
    if (!message.empty()) {
        view_.message = message;
        ++view_.messageRev;
    }
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    std::printf("[BeatFlow] %s\n", message.empty() ? "done" : message.c_str());
}

/* What the board starts with: the beat last saved or opened, else the
 * first drum kit, the first 808 and the first instrument -- a beat ready to
 * play into. */
void Worker::doBoot() {
    const std::string sd = crosspad::kitFsPath("/");
    const std::string root = (sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd) + "/BEATS";
    std::string last;
    if (readText(root + "/.last", last)) {
        while (!last.empty() && (last.back() == '\n' || last.back() == '\r' || last.back() == ' ')) last.pop_back();
        const std::string folder = root + "/" + last;
        /* Named again once it is open: a beat the board went down on is not
         * opened by itself on every start after. */
        crosspad::getFileSystem().remove((root + "/.last").c_str());
        if (!last.empty() && crosspad::getFileSystem().exists(beatFile(folder + "/beat.json").c_str())) {
            doOpen(folder);
            return;
        }
    }
    doLoadKit(0);
    doLoadInstrument(kBass, 0);
    doLoadInstrument(kPitch, 0);
}

void Worker::run() {
    doScan();
    doBoot();
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
            const uint32_t jobs = pending_;
            pending_ = 0;
            const int kit = reqKit_, bass = reqBass_, pitch = reqPitch_, slice = reqSlice_;
            const int32_t cut = reqCutFrames_;
            reqCutFrames_ = 0;
            const ChopMode mode = reqChop_;
            const Slices hand = reqCuts_;
            std::vector<PadJob> pads;
            pads.swap(reqPads_);
            const std::string sample = reqSample_, folder = reqFolder_;
            const BeatMeta meta = reqMeta_;
            const bool quiet = reqQuiet_;
            const uint8_t seq = reqSeq_;
            const uint8_t fTrack = reqFreezeTrack_, fSeq = reqFreezeSeq_;
            xSemaphoreGive((SemaphoreHandle_t)lock_);
            if (!jobs) break;
            /* A beat opened brings its own sounds: what was asked before it is
             * moot, but for saving the one it takes the place of. */
            if (jobs & kJobOpen) {
                if (jobs & kJobSave) doSave(meta, quiet);
                doOpen(folder);
                continue;
            }
            if (jobs & kJobScan) doScan();
            if (jobs & kJobKit) doLoadKit(kit);
            for (const PadJob& p : pads) doLoadPad(p, baseName(p.path));
            if (jobs & kJobBass) doLoadInstrument(kBass, bass);
            if (jobs & kJobPitch) doLoadInstrument(kPitch, pitch);
            if (jobs & kJobClear) doClearSample();
            if (jobs & kJobSample) doLoadSample(sample, nullptr, view_.chopMode);
            if (jobs & kJobChop) doRechop(mode);
            if ((jobs & kJobCut) && cut) doMoveCut(slice, cut);
            if (jobs & kJobHand) doSetCuts(hand);
            if (jobs & kJobSave) doSave(meta, quiet);
            if (jobs & kJobExport) doExport(meta, seq);
            if (jobs & kJobRelease) doRelease();
            if (jobs & kJobFreeze) doFreeze(fTrack, fSeq);
        }
    }
}

// ── sets ─────────────────────────────────────────────────────────────────

/* Waits (bounded) for the render to take what was published: the audio task
 * runs every few milliseconds, so this is a block or two. */
void Worker::attach(uint8_t track, const SoundSet* set) {
    RamSampler& s = player_->sampler();
    s.publish(track, set);
    for (int i = 0; i < 200 && s.acked(track) != set; ++i) vTaskDelay(pdMS_TO_TICKS(5));
}

void Worker::detach(uint8_t track) { attach(track, nullptr); }

void Worker::publishDrums(int next) {
    attach(kDrums, &drums_[next]);
    drumsAt_ = next;
}

void Worker::publishSlices() {
    const int next = slicesAt_ ^ 1;
    slicesToSet(&sampleBuf_, view_.slices, slices_[next]);
    attach(kSample, sampleBuf_.data ? &slices_[next] : nullptr);
    slicesAt_ = next;
}

// ── lists ────────────────────────────────────────────────────────────────

void Worker::doScan() {
    setBusy("szukam kitów");
    std::vector<ListEntry> kits, drumKits, basses, eights, pitches, sliceKits, samples, beats;
    /* An instrument by what it is called: 808s and basses for the 808 tab,
     * the rest for PITCH. */
    auto file = [&](const ListEntry& e, const std::string& kind) {
        const std::string n = lower(kind);
        (n.find("808") != std::string::npos ? eights : n.find("bass") != std::string::npos ? basses : pitches).push_back(e);
    };
    if (crosspad::IKitManager* km = crosspad::getKitManager()) {
        /* A folder at a time: the list a scan leaves is only that folder's. */
        for (const char* dir : crosspad::KitFolders::kAll) {
            km->scanKits(dir);
            for (int i = 0; i < km->getKitCount(); ++i) {
                const crosspad::KitInfo* k = km->getKit(i);
                if (!k || k->path.empty()) continue;
                ListEntry e{k->path, k->name.empty() ? baseName(k->path) : k->name};
                if (k->engine == crosspad::KitEngine::Pitched) file(e, k->name + " " + k->category);
                else if (k->engine == crosspad::KitEngine::Slice) sliceKits.push_back(e);
                else if (k->isDrums() || crosspad::KitFolders::in(k->path, crosspad::KitFolders::kDrums)) drumKits.push_back(e);
                else kits.push_back(e);
            }
        }
    }
    auto byName = [](const ListEntry& a, const ListEntry& b) { return a.name < b.name; };
    drumKits.insert(drumKits.end(), kits.begin(), kits.end());
    drumKits.push_back(ListEntry{"", "PUSTY KIT"});   // sixteen pads to record and pick for

    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    const std::string sd = crosspad::kitFsPath("/");
    const std::string root = sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd;
    fs.forEach(root + kInstrumentsDir, [&](const char* name, bool isDir) {
        if (!isDir || name[0] == '.') return;
        const std::string json = std::string(kInstrumentsDir) + "/" + name + "/" + crosspad::IInstrumentHost::kFileName;
        if (!fs.exists((root + json).c_str())) return;
        std::string shown = name;
        std::replace(shown.begin(), shown.end(), '_', ' ');
        file(ListEntry{json, shown}, name);
    });
    std::sort(eights.begin(), eights.end(), byName);
    std::sort(basses.begin(), basses.end(), byName);
    std::sort(pitches.begin(), pitches.end(), byName);
    eights.insert(eights.end(), basses.begin(), basses.end());
    basses.swap(eights);
    basses.push_back(ListEntry{"", "SINE 808"});
    if (pitches.empty()) pitches = basses;

    for (const ListEntry& e : sliceKits) samples.push_back(ListEntry{e.path, "KIT " + e.name});
    for (const char* dir : {"/crosspad/recordings", "/BEATS/SAMPLES", "/SAMPLES", "/crosspad/samples"}) {
        const std::string d = root + dir;
        fs.forEach(d, [&](const char* name, bool isDir) {
            if (samples.size() >= 400) return false;
            if (name[0] == '.') return true;
            const std::string full = d + "/" + name;
            if (isDir) {
                fs.forEach(full, [&](const char* n2, bool dir2) {
                    if (!dir2 && n2[0] != '.' && lower(n2).size() > 4 && lower(n2).compare(std::strlen(n2) - 4, 4, ".wav") == 0)
                        samples.push_back(ListEntry{full + "/" + n2, std::string(name) + "/" + baseName(n2)});
                    return samples.size() < 400;
                });
            } else if (lower(name).size() > 4 && lower(name).compare(std::strlen(name) - 4, 4, ".wav") == 0) {
                samples.push_back(ListEntry{full, baseName(name)});
            }
            return true;
        });
    }
    const std::string beatsDir = root + "/BEATS";
    fs.forEach(beatsDir, [&](const char* name, bool isDir) {
        if (!isDir || name[0] == '.' || !std::strcmp(name, "SAMPLES")) return true;
        const std::string folder = beatsDir + "/" + name;
        if (fs.exists(beatFile(folder + "/beat.json").c_str())) beats.push_back(ListEntry{folder, name});
        return beats.size() < 200;
    });
    std::sort(beats.begin(), beats.end(), byName);

    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.kits.swap(drumKits);
    view_.basses.swap(basses);
    view_.pitches.swap(pitches);
    view_.samples.swap(samples);
    view_.beats.swap(beats);
    view_.listsReady = true;
    ++view_.listsRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    std::printf("[BeatFlow] lists: %u kits, %u 808, %u pitch, %u samples, %u beats\n", (unsigned)view_.kits.size(),
                (unsigned)view_.basses.size(), (unsigned)view_.pitches.size(), (unsigned)view_.samples.size(), (unsigned)view_.beats.size());
    done("");
}

// ── sounds ───────────────────────────────────────────────────────────────

bool Worker::doLoadKit(int index) {
    if (index < 0 || index >= (int)view_.kits.size()) return false;
    const ListEntry e = view_.kits[(size_t)index];
    setBusy("wczytuję kit");
    std::unique_ptr<crosspad::KitInfo> kit(new (std::nothrow) crosspad::KitInfo());
    crosspad::IKitManager* km = crosspad::getKitManager();
    if (!kit || (!e.path.empty() && (!km || !km->readKitCopy(e.path, *kit)))) {
        done("nie mogę odczytać kitu " + e.name);
        return false;
    }
    detach(kDrums);
    for (auto& b : drumBuf_) {
        if (b) freeWav(*b, kPsram);
        b.reset(new SampleBuf());
    }
    SoundSet& set = drums_[drumsAt_];
    set = SoundSet{};
    int loaded = 0;
    std::string why;
    for (int p = 0; p < SoundSet::kSounds; ++p) {
        crosspad::Pad& pad = kit->pads[p];
        if (pad.samples.empty() || pad.samples[0].sample.empty()) continue;
        const crosspad::SampleSlot& slot = pad.samples[0];
        const std::string path = crosspad::kitFsPath(crosspad::resolveKitSamplePath(kit->path, slot.sample));
        if (!loadWav(crosspad::getFileSystem(), path, *drumBuf_[p], kPsram, kMaxDrumFrames, &why)) {
            std::printf("[BeatFlow] pad %d: %s (%s)\n", p + 1, why.c_str(), path.c_str());
            continue;
        }
        Sound& s = set.pad[p];
        s.buf = drumBuf_[p].get();
        s.start = slot.start < s.buf->frames ? slot.start : 0;
        s.end = slot.end > s.start && slot.end <= s.buf->frames ? slot.end : 0;
        s.gain = crosspad::SamplerKit::volumeToGain(pad.volume);
        s.pan = crosspad::SamplerKit::panToBalance(pad.pan + 64);
        s.ratio = pad.pitch ? std::pow(2.0f, (float)pad.pitch / 12.0f) : 1.0f;
        s.choke = (uint8_t)std::clamp(pad.choke_group, 0, 7);
        ++loaded;
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.progress = (uint8_t)((p + 1) * 100 / SoundSet::kSounds);
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    }
    publishDrums(drumsAt_);
    kitPath_ = e.path;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.ownPads = 0;
    ++view_.padsRev;
    view_.kit = index;
    view_.kitName = e.name;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    char msg[96];
    std::snprintf(msg, sizeof msg, "kit %s: %d padów", e.name.c_str(), loaded);
    done(msg);
    return loaded > 0;
}

/* The rest of the kit plays on: the pad's new sound goes in with a new set,
 * and its old one is freed once the render has let go of it. */
bool Worker::doLoadPad(const PadJob& job, const std::string& name) {
    const uint8_t p = job.pad;
    setBusy("wczytuję pad");
    std::unique_ptr<SampleBuf> buf(new SampleBuf());
    std::string why;
    if (!loadWav(crosspad::getFileSystem(), job.path, *buf, kPsram, kMaxDrumFrames, &why)) {
        done("pad " + std::to_string(p + 1) + ": " + why);
        return false;
    }
    if (job.take) trimTake(*buf);
    const int next = drumsAt_ ^ 1;
    drums_[next] = drums_[drumsAt_];
    Sound s;
    s.buf = buf.get();
    s.choke = drums_[next].pad[p].choke;   // a hat stays a hat
    drums_[next].pad[p] = s;
    publishDrums(next);
    if (drumBuf_[p]) freeWav(*drumBuf_[p], kPsram);
    drumBuf_[p] = std::move(buf);
    padFrom_[p] = job.take ? std::string() : job.path;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.ownPads |= (uint16_t)(1u << p);
    view_.padName[p] = name;
    ++view_.padsRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    done("pad " + std::to_string(p + 1) + ": " + name);
    return true;
}

bool Worker::doLoadInstrument(uint8_t track, int index) {
    const auto& list = track == kBass ? view_.basses : view_.pitches;
    if (index < 0 || index >= (int)list.size()) return false;
    const ListEntry e = list[(size_t)index];
    setBusy(track == kBass ? "wczytuję 808" : "wczytuję instrument");
    const int n = track == kBass ? 0 : 1;
    auto& bufs = noteBuf_[n];
    SoundSet& set = notes_[n];
    detach(track);
    for (auto& b : bufs) freeWav(b, kPsram);
    set = SoundSet{};
    set.pitched = true;
    int zones = 0;
    if (e.path.empty()) {
        if (synth808(bufs[0])) {
            set.pad[0].buf = &bufs[0];
            set.pad[0].root = kDefaultRoot;
            zones = 1;
        }
        set.releaseFrames = 4410;
    } else {
        std::unique_ptr<crosspad::KitInfo> kit(new (std::nothrow) crosspad::KitInfo());
        crosspad::IKitManager* km = crosspad::getKitManager();
        if (kit && km && km->readKitCopy(e.path, *kit)) {
            const crosspad::InstrumentSpec& ins = kit->instrument;
            set.releaseFrames = (uint32_t)ins.releaseMs * 44;
            std::string why;
            for (const crosspad::InstrumentZoneSpec& z : ins.zones) {
                if (zones >= SoundSet::kSounds) break;
                const std::string path = crosspad::kitFsPath(crosspad::resolveKitSamplePath(kit->path, z.sample));
                SampleBuf& b = bufs[zones];
                if (!loadWav(crosspad::getFileSystem(), path, b, kPsram, kMaxZoneFrames, &why)) {
                    std::printf("[BeatFlow] zone %s: %s\n", path.c_str(), why.c_str());
                    continue;
                }
                Sound& s = set.pad[zones];
                s.buf = &b;
                s.root = z.root >= 0.0f ? z.root : (float)ins.baseNote;
                s.start = z.start < b.frames ? z.start : 0;
                if (z.loopEnd > z.loopStart && z.loopEnd <= b.frames) {
                    s.loopStart = z.loopStart;
                    s.loopEnd = z.loopEnd;
                    bakeLoopFade(b, z.loopStart, z.loopEnd, z.loopXfade);
                }
                ++zones;
            }
        }
    }
    attach(track, zones ? &set : nullptr);
    notePath_[n] = e.path;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    (track == kBass ? view_.bass : view_.pitch) = index;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    done(zones ? e.name : e.name + ": nie wczytany");
    return zones > 0;
}

bool Worker::doLoadSample(const std::string& path, const Slices* cuts, ChopMode mode) {
    if (path.empty()) return false;
    setBusy("wczytuję sample");
    detach(kSample);
    freeWav(sampleBuf_, kPsram);
    std::string why, wav = path, name = baseName(path);
    /* A Slicer kit: its loop, its cuts, and its PITCH as the loop's rate. */
    Slices kitCuts;
    int8_t kitPitch = 0;
    if (path.size() > 5 && path.compare(path.size() - 5, 5, ".json") == 0) {
        std::unique_ptr<crosspad::KitInfo> kit(new (std::nothrow) crosspad::KitInfo());
        crosspad::IKitManager* km = crosspad::getKitManager();
        wav.clear();
        if (kit && km && km->readKitCopy(path, *kit)) {
            name = kit->name;
            kitPitch = kit->pitch;
            for (int p = 0; p < Slices::kMax; ++p) {
                const auto& slots = kit->pads[p].samples;
                if (slots.empty() || slots[0].sample.empty()) continue;
                if (wav.empty()) wav = crosspad::kitFsPath(crosspad::resolveKitSamplePath(kit->path, slots[0].sample));
                kitCuts.start[kitCuts.count++] = slots[0].start;
                kitCuts.end = std::max<uint32_t>(kitCuts.end, slots[0].end);
            }
            std::sort(kitCuts.start, kitCuts.start + kitCuts.count);
            cuts = &kitCuts;
        }
    }
    /* What fits: the largest free block less a margin for the screen, taken as stereo. */
    uint32_t maxFrames = kMaxSampleFrames;
#if defined(ESP_PLATFORM)
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    const size_t room = largest > kUiReserve ? largest - kUiReserve : 0;
    maxFrames = std::min<uint32_t>(maxFrames, (uint32_t)(room / 4));
#endif
    const bool ok = maxFrames > 4410 &&
                    loadWav(crosspad::getFileSystem(), wav, sampleBuf_, kPsram, maxFrames, &why);
    if (maxFrames <= 4410) why = "za mało pamięci na sample";
    if (ok && kitPitch) sampleBuf_.rate = (uint32_t)std::lround(sampleBuf_.rate * std::pow(2.0, kitPitch / 12.0));
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.hasSample = ok;
    view_.chopMode = mode;
    if (ok) {
        if (cuts && cuts->count && cuts->end && cuts->end <= sampleBuf_.frames &&
            cuts->start[cuts->count - 1] < cuts->end) view_.slices = *cuts;
        else chop(sampleBuf_, mode, view_.slices);
        overview(sampleBuf_, view_.wave, (int)sizeof view_.wave);
        view_.sampleFrames = sampleBuf_.frames;
        view_.sampleSeconds = (float)sampleBuf_.frames / (float)sampleBuf_.rate;
        view_.sampleName = name;
    } else {
        view_.slices = Slices{};
        view_.sampleFrames = 0;
        view_.sampleSeconds = 0;
        view_.sampleName.clear();
        std::memset(view_.wave, 0, sizeof view_.wave);
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    sampleFrom_ = ok ? path : std::string();
    if (ok) publishSlices();
    done(ok ? "SLICER: " + name : "SLICER: " + why);
    return ok;
}

void Worker::doRechop(ChopMode mode) {
    if (!sampleBuf_.data) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.chopMode = mode;
    chop(sampleBuf_, mode, view_.slices);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    publishSlices();
}

void Worker::doMoveCut(int slice, int32_t frames) {
    if (!sampleBuf_.data) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    beatflow::moveCut(view_.slices, slice, frames);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    publishSlices();
}

void Worker::doSetCuts(const Slices& cuts) {
    if (!sampleBuf_.data || !cuts.count) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.chopMode = ChopMode::Hand;
    view_.slices = cuts;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    publishSlices();
}

void Worker::doClearSample() {
    detach(kSample);
    freeWav(sampleBuf_, kPsram);
    sampleFrom_.clear();
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.hasSample = false;
    view_.slices = Slices{};
    view_.sampleFrames = 0;
    view_.sampleSeconds = 0;
    view_.sampleName.clear();
    std::memset(view_.wave, 0, sizeof view_.wave);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

// ── beats ────────────────────────────────────────────────────────────────

void Worker::doSave(const BeatMeta& in, bool quiet) {
    if (!quiet) setBusy("zapisuję");
    auto over = [this](bool ok) {
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.saveOk = ok;
        ++view_.saveRev;
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    };
    std::unique_ptr<BeatData> beat(new (std::nothrow) BeatData());
    if (!beat) {
        done("za mało pamięci, nie zapisano");
        over(false);
        return;
    }
    player_->engine().readBeat(*beat);
    BeatMeta meta = in;
    meta.kit = kitPath_;
    meta.bass = notePath_[0];
    meta.pitch = notePath_[1];
    meta.hasSample = sampleBuf_.data != nullptr;
    meta.sampleFrom = view_.sampleName;
    meta.chopMode = view_.chopMode;
    meta.slices = view_.slices;
    meta.ownPads = view_.ownPads;
    for (int p = 0; p < kPads; ++p) meta.padName[p] = view_.padName[p];
    const std::string sd = crosspad::kitFsPath("/");
    const std::string root = (sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd) + "/BEATS";
    const std::string folder = root + "/" + beatFolderName(meta.name);
    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    fs.makeDir(root.c_str());
    fs.makeDir(folder.c_str());
    bool ok = writeText(folder + "/beat.json.part", beatJson(*beat, meta));
    if (ok) {
        std::FILE* f = std::fopen((folder + "/seq.bin.part").c_str(), "wb");
        ok = f && writeSeqBin(f, *beat);
        if (f) ok = std::fclose(f) == 0 && ok;
    }
    /* The sample only when it is not the one already there (an opened beat's). */
    const std::string wav = folder + "/sample.wav";
    if (ok && meta.hasSample && sampleFrom_ != wav) ok = writeWav((wav + ".part").c_str(), sampleBuf_);
    for (int p = 0; ok && p < kPads; ++p) {
        if (!(meta.ownPads & (1u << p))) continue;
        const std::string path = padFile(folder, p);
        if (padFrom_[p] == path) continue;
        ok = writeWav((path + ".part").c_str(), *drumBuf_[p]) && swapIn(path);
        if (ok) padFrom_[p] = path;
    }
    if (ok) {
        for (const char* n : {"/seq.bin", "/beat.json"}) ok = swapIn(folder + n) && ok;
        if (meta.hasSample && sampleFrom_ != wav) {
            ok = swapIn(wav) && ok;
            if (ok) sampleFrom_ = wav;
        } else if (!meta.hasSample) {
            fs.remove(wav.c_str());
        }
    }
    if (ok) writeText(root + "/.last", beatFolderName(meta.name));
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (ok) {
        view_.folder = folder;
        /* Into the list by itself: a scan reads every kit on the card. */
        const std::string name = beatFolderName(meta.name);
        auto at = std::lower_bound(view_.beats.begin(), view_.beats.end(), name,
                                   [](const ListEntry& e, const std::string& n) { return e.name < n; });
        if (at == view_.beats.end() || at->name != name) {
            view_.beats.insert(at, ListEntry{folder, name});
            ++view_.listsRev;
        }
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    if (!ok) done("nie udało się zapisać, sprawdź kartę");
    else if (!quiet) done("zapisano " + beatFolderName(meta.name));
    over(ok);
}

void Worker::doOpen(const std::string& folder) {
    setBusy("otwieram beat");
    std::string text, why;
    if (!opened_) opened_ = new (std::nothrow) BeatData();
    BeatMeta meta;
    if (!opened_ || !readText(beatFile(folder + "/beat.json"), text)) { done("nie mogę otworzyć beatu"); return; }
    new (opened_) BeatData();    // built where it lies: over 100 kB, no stack here holds a copy
    if (!parseBeatJson(text, *opened_, meta, &why)) { done(why); return; }
    if (std::FILE* f = std::fopen(beatFile(folder + "/seq.bin").c_str(), "rb")) {
        if (!readSeqBin(f, *opened_)) std::printf("[BeatFlow] %s/seq.bin: unreadable, events left out\n", folder.c_str());
        std::fclose(f);
    }
    auto find = [](const std::vector<ListEntry>& list, const std::string& path) {
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].path == path) return (int)i;
        return -1;
    };
    const int kit = find(view_.kits, meta.kit);
    const int bass = find(view_.basses, meta.bass);
    if (kit >= 0 && (kit != view_.kit || view_.ownPads)) doLoadKit(kit);
    for (int p = 0; p < kPads; ++p)
        if (meta.ownPads & (1u << p)) doLoadPad(PadJob{(uint8_t)p, beatFile(padFile(folder, p)), false}, meta.padName[p]);
    const int pitch = find(view_.pitches, meta.pitch);
    if (bass >= 0 && bass != view_.bass) doLoadInstrument(kBass, bass);
    if (pitch >= 0 && pitch != view_.pitch) doLoadInstrument(kPitch, pitch);
    /* What the card no longer has gets a sound all the same, and is said. */
    const bool missing = kit < 0 || bass < 0 || (pitch < 0 && !meta.pitch.empty());
    if (view_.kit < 0) doLoadKit(0);
    if (view_.bass < 0) doLoadInstrument(kBass, 0);
    if (view_.pitch < 0) doLoadInstrument(kPitch, 0);
    if (meta.hasSample) doLoadSample(beatFile(folder + "/sample.wav"), &meta.slices, meta.chopMode);
    else doClearSample();
    if (view_.hasSample && !meta.sampleFrom.empty()) {   // its own name, not sample.wav's (0.1 wrote a path)
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.sampleName = meta.sampleFrom.find('/') == std::string::npos ? meta.sampleFrom : baseName(meta.sampleFrom);
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    }
    const size_t slash = folder.rfind('/');
    const std::string sd = crosspad::kitFsPath("/");
    const std::string root = (sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd) + "/BEATS";
    writeText(root + "/.last", folder.substr(slash + 1));
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.opened = opened_;
    view_.openedMeta = meta;
    view_.folder = folder;
    ++view_.openedRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    done("otwarto " + meta.name + (missing ? " (brak części dźwięków na karcie)" : ""));
}

void Worker::doExport(const BeatMeta& meta, uint8_t seq) {
    setBusy("eksport");
    std::unique_ptr<BeatData> beat(new (std::nothrow) BeatData());
    if (!beat) { done("za mało pamięci na eksport"); return; }
    player_->engine().readBeat(*beat);
    ExportJob job;
    job.beat = beat.get();
    for (uint8_t t = 0; t < kTracks; ++t) job.sets[t] = player_->sampler().acked(t);
    for (int p = 0; p < kPads; ++p) job.pads[p] = meta.pads[p];
    job.master = meta.master;
    for (uint8_t t = 0; t < kTracks; ++t)
        job.level[t] = player_->engine().audible(t) ? (float)meta.level[t] / 100.0f : 0.0f;
    job.rate = player_->rate();
    job.seq = seq;
    const std::string sd = crosspad::kitFsPath("/");
    const std::string root = (sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd) + "/BEATS";
    const std::string folder = root + "/" + beatFolderName(meta.name);
    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    fs.makeDir(root.c_str());
    fs.makeDir(folder.c_str());
    std::string path;
    for (int n = 1; n < 1000; ++n) {
        char name[32];
        std::snprintf(name, sizeof name, "/export_%02d.wav", n);
        path = folder + name;
        if (!fs.exists(path.c_str())) break;
    }
    std::string why;
    const bool ok = beatflow::exportBeat(
        job, path.c_str(),
        [](void* ctx, uint8_t pct) {
            auto* self = static_cast<Worker*>(ctx);
            xSemaphoreTake((SemaphoreHandle_t)self->lock_, portMAX_DELAY);
            self->view_.progress = pct;
            self->touch();
            xSemaphoreGive((SemaphoreHandle_t)self->lock_);
            vTaskDelay(1);   // a render is faster than real time: let the lower tasks breathe
            return true;
        },
        this, &why);
    done(ok ? "wyeksportowano " + baseName(path) + ".wav" : "eksport: " + why);
}

void Worker::doFreeze(uint8_t track, uint8_t seq) {
    PadMix pads[kPads];
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    for (int p = 0; p < kPads; ++p) pads[p] = reqMix_[p];
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    setBusy("zamrażam");
    std::unique_ptr<BeatData> beat(new (std::nothrow) BeatData());
    auto* fz = new (std::nothrow) FrozenAudio();
    if (!beat || !fz) {
        delete fz;
        done("za mało pamięci na zamrożenie");
        return;
    }
    player_->engine().readBeat(*beat);
    ExportJob job;
    job.beat = beat.get();
    for (uint8_t t = 0; t < kTracks; ++t) job.sets[t] = player_->sampler().acked(t);
    for (int p = 0; p < kPads; ++p) job.pads[p] = pads[p];
    job.master.on = false;
    job.rate = player_->rate();
    job.seq = seq;
    std::string why;
    if (!renderFreeze(job, track, *fz, kPsram, &why)) {
        delete fz;
        done("zamrożenie: " + why);
        return;
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.frozen = fz;
    ++view_.frozenRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    static constexpr const char* kNames[kTracks] = {"bębny", "slicer", "808", "pitch"};
    char msg[64];
    std::snprintf(msg, sizeof msg, "zamrożono %s %c (%u kB)", kNames[track],
                  'A' + seq, (unsigned)(fz->frames * 4 / 1024));
    done(msg);
}

void Worker::doRelease() {
    const FrozenAudio* list[kMaxRetired];
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    std::memcpy(list, retired_, sizeof list);
    std::memset(retired_, 0, sizeof retired_);
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    for (const FrozenAudio* f : list) {
        if (!f) continue;
        psramFree(const_cast<int16_t*>(f->pcm));
        delete f;
    }
}

} // namespace beatflow
