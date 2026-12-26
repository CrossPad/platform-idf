// SPDX-License-Identifier: GPL-3.0-or-later
#include "BeatFlowWorker.hpp"

#include "beatflow/CardSound.hpp"
#include "beatflow/Export.hpp"
#include "beatflow/MicClean.hpp"

#include <crosspad/audio/IInputGain.hpp>
#include <crosspad/dsp/FftFactory.hpp>
#include <crosspad/dsp/PitchDetector.hpp>
#include <crosspad/instrument/IInstrumentHost.hpp>
#include <crosspad/instrument/PitchedKitLoader.hpp>
#include <crosspad/instrument/SampleBank.hpp>
#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitFolders.hpp>
#include <crosspad/kit/KitInfo.hpp>
#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/platform/IFileSystem.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/sampler/BlockPool.hpp>

#include <algorithm>
#include <atomic>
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

/* The sampler engine's side of the card: its streaming task (audio_bg) takes
 * Beat Flow's voices along, its reader keeps the files open between refills
 * and bounces them into PSRAM. main/audio/audio_module.cpp, main/sample_player_port.cpp. */
extern "C" void audio_bg_set_pass(void (*pass)(void));
extern "C" void audio_rt_set_overload_hook(void (*hook)(bool over));
extern "C" uint32_t sample_port_pread(const char* path, uint32_t offset, void* dst, uint32_t bytes);
void sample_player_port_forget_dir(const char* dir);
#else
  #include "FreeRTOS.h"
  #include "semphr.h"
  #include "task.h"
#endif

namespace beatflow {

namespace {

constexpr const char* kInstrumentsDir = "/crosspad/pitchplay";   // Pitch Play's library
constexpr uint32_t kStackBytes = 16384;
constexpr uint32_t kMaxSampleFrames = 180 * 44100;  // SLICER's sample: three minutes, the time its level takes to read
/* What the sounds hold of the memory. Drums and slices: the heads of Studio's
 * sampler, 64 kB a sample (0.37 s of stereo) or all of a shorter one, halved
 * until the kit fits, 16 kB at the least. An instrument is held whole. */
constexpr uint32_t kDrumBudget = 1024 * 1024, kSampleBudget = 1024 * 1024, kNoteBudget = 768 * 1024;
/* The rings of the voices past their heads: 16 kB blocks, six a voice, a page
 * a ring. A few are held; more are taken when that many voices stream. */
constexpr uint32_t kBlockBytes = 16384, kRings = 6, kRingsMost = 24;
constexpr uint8_t  kDefaultRoot = 36;               // SINE 808's note: C1
/* PSRAM left free. Kits are planned and instruments stop at the first, so there is
 * room for one more sound on a pad or in SLICER, which may go down to the
 * second; what is worked with for a moment and given back, to the third. */
constexpr size_t   kUiReserve = 512 * 1024, kPadReserve = 256 * 1024, kWorkReserve = 128 * 1024;
constexpr size_t   kToneQuick = 32 * 1024, kInternalReserve = 40 * 1024;     // of internal RAM: the largest piece FX take, what they leave
constexpr size_t   kToneWork = 192 * 1024;          // what a slice tried takes beside its sound: the room, the card's piece, PITCH
constexpr size_t   kFreezeReserve = 1536 * 1024;    // and to the sounds as well by a freeze, which can be long

enum : uint32_t {
    kJobScan = 1u << 0, kJobKit = 1u << 1, kJobBass = 1u << 2, kJobSample = 1u << 3, kJobChop = 1u << 4,
    kJobCut = 1u << 5, kJobClear = 1u << 6, kJobSave = 1u << 7, kJobOpen = 1u << 8, kJobExport = 1u << 9,
    kJobFreeze = 1u << 10, kJobRelease = 1u << 11, kJobPitch = 1u << 12, kJobPad = 1u << 13,
    kJobHand = 1u << 14, kJobBrowse = 1u << 15, kJobEdit = 1u << 16, kJobInspect = 1u << 17,
    kJobSlice = 1u << 18, kJobTone = 1u << 19, kJobTry = 1u << 20,
    kJobSliceTone = 1u << 21, kJobCopy = 1u << 22,
};
/// What makes a slice being tried moot.
constexpr uint32_t kEndsTrial = kJobTry | kJobTone | kJobSliceTone | kJobOpen | kJobSample | kJobClear;

uint32_t psramFreeBytes() {
#if defined(ESP_PLATFORM)
    return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#else
    return hostPsramFree;
#endif
}

void* psramAllocLeaving(size_t n, size_t reserve) {
    /* A sound too many is left out, not taken from the screen: LVGL lives in
     * the same memory and a failed allocation there is a panic. */
    if (psramFreeBytes() < n + reserve) return nullptr;
#if defined(ESP_PLATFORM)
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::malloc(n);
#endif
}
void* psramAlloc(size_t n) { return psramAllocLeaving(n, kUiReserve); }
void* workAlloc(size_t n) { return psramAllocLeaving(n, kWorkReserve); }
/// What FX go over again and again, out of internal RAM for as long as they take: twice as fast.
void* toneAlloc(size_t n) {
#if defined(ESP_PLATFORM)
    constexpr uint32_t kCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (n <= kToneQuick && heap_caps_get_free_size(kCaps) >= n + kInternalReserve)
        if (void* p = heap_caps_malloc(n, kCaps)) return p;
#endif
    return workAlloc(n);
}

/// What the heads leave free; the worker is the only one that loads them.
size_t s_headReserve = kUiReserve;
struct PadRoom {
    const size_t before = s_headReserve;     // one inside another leaves the outer's
    PadRoom() { s_headReserve = kPadReserve; }
    ~PadRoom() { s_headReserve = before; }
};

void psramFree(void* p) {
#if defined(ESP_PLATFORM)
    heap_caps_free(p);
#else
    std::free(p);
#endif
}
const Allocator kFreezeMem{[](size_t n) { return psramAllocLeaving(n, kFreezeReserve); }, psramFree};

/// @p most, or what there is of it over @p reserve.
uint32_t budget(uint32_t most, size_t reserve = kUiReserve) {
    const uint32_t free = psramFreeBytes();
    return std::min<uint32_t>(most, free > reserve ? free - (uint32_t)reserve : 0);
}

/// The head of one more pad: shorter as the memory fills, so the next pads fit too.
uint32_t padHead() {
    const crosspad::HeadPlan plan;
    return std::clamp(budget(~0u, kPadReserve) / 8, plan.headBytesMin, plan.headBytes);
}

/* Internal RAM: the pool counts with read-modify-write atomics and its lock is
 * a critical section, as the engine's own. */
crosspad::BlockPool s_pool;
StudioSampler* s_streamed = nullptr;       // the live one: audio_bg fills its rings

#if defined(ESP_PLATFORM)
portMUX_TYPE s_poolMux = portMUX_INITIALIZER_UNLOCKED;
uint32_t streamRead(const char* path, uint32_t offset, void* dst, uint32_t bytes) {
    return (inMemory(path) ? readFileAt : sample_port_pread)(path, offset, dst, bytes);
}
constexpr CardRead kStreamRead = streamRead;
#else
constexpr CardRead kStreamRead = readFileAt;
#endif

bool startPool() {
    crosspad::BlockPool::Config c;
    c.blockBytes = kBlockBytes;
    c.pageBytes = kBlockBytes * StudioSampler::kRingBlocks;
    c.maxPages = kRingsMost;
    c.alloc = [](size_t n, void*) { return psramAlloc(n); };
    c.free = [](void* p, void*) { psramFree(p); };
#if defined(ESP_PLATFORM)
    c.lock = [](void*) { portENTER_CRITICAL(&s_poolMux); };
    c.unlock = [](void*) { portEXIT_CRITICAL(&s_poolMux); };
#endif
    return s_pool.configure(c) && s_pool.reserve(kRings * StudioSampler::kRingBlocks) > 0;
}

/* The pool's pages have one owner at a time: the streaming task takes more
 * when its voices wait, the worker's export too, and gives them back. */
std::atomic_flag s_poolPages = ATOMIC_FLAG_INIT;

void growPool(uint32_t blocks) {
    if (s_poolPages.test_and_set(std::memory_order_acquire)) return;   // asked again next pass
    s_pool.reserve(s_pool.stats().blocksUsed + blocks);
    s_poolPages.clear(std::memory_order_release);
}

void trimPool() {
    if (s_poolPages.test_and_set(std::memory_order_acquire)) return;
    if (s_pool.stats().pages > kRings) {
        s_pool.trim();
        s_pool.reserve(kRings * StudioSampler::kRingBlocks);
    }
    s_poolPages.clear(std::memory_order_release);
}

/// The files of @p folder let go of, so one there can be replaced.
void forgetFiles(const std::string& folder) {
#if defined(ESP_PLATFORM)
    sample_player_port_forget_dir(folder.c_str());
#else
    (void)folder;
#endif
}

std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

bool isWav(const std::string& name) { return name.size() > 4 && lower(name.substr(name.size() - 4)) == ".wav"; }

/// As a person sorts: letters of either case as one, a number by what it is worth (2 before 10).
bool before(const std::string& a, const std::string& b) {
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t i = 0, k = 0;
    while (i < a.size() && k < b.size()) {
        if (digit(a[i]) && digit(b[k])) {
            uint32_t x = 0, y = 0;
            while (i < a.size() && digit(a[i])) x = x * 10 + (uint32_t)(a[i++] - '0');
            while (k < b.size() && digit(b[k])) y = y * 10 + (uint32_t)(b[k++] - '0');
            if (x != y) return x < y;
            continue;
        }
        const char x = a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] + 32) : a[i], y = b[k] >= 'A' && b[k] <= 'Z' ? (char)(b[k] + 32) : b[k];
        if (x != y) return (uint8_t)x < (uint8_t)y;
        ++i, ++k;
    }
    return a.size() - i < b.size() - k;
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

/// The sample through @p made, in a beat's folder.
std::string tonedFile(const std::string& folder, const Tone& made) {
    uint32_t h = 2166136261u;
    for (int8_t v : made.v) h = (h ^ (uint8_t)v) * 16777619u;
    char n[32];
    std::snprintf(n, sizeof n, "/sample_fx_%08x.wav", (unsigned)h);
    return folder + n;
}

std::string beatsRoot() {
    const std::string sd = crosspad::kitFsPath("/");
    return (sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd) + "/BEATS";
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

/* The 808 when the card has none: a sine that drops an octave into its
 * note, two seconds long -- an 808 of sorts, rooted on C1. */
crosspad::SampleBank* synth808(uint32_t engineRate) {
    const uint32_t rate = 44100, frames = rate * 2;
    std::unique_ptr<crosspad::SampleBank> bank(new (std::nothrow) crosspad::SampleBank([](size_t n) { return psramAllocLeaving(n, kPadReserve); }, psramFree));
    int16_t* d = bank ? bank->allocPcm(frames) : nullptr;
    if (!d) return nullptr;
    const double f0 = 440.0 * std::pow(2.0, (kDefaultRoot - 69) / 12.0);
    double phase = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        const double t = (double)i / rate;
        const double f = f0 * (1.0 + 1.0 * std::exp(-t * 30.0));
        phase += f / rate;
        const double env = std::min(1.0, t * 400.0) * std::exp(-t * 1.6);
        d[i] = (int16_t)(std::sin(6.283185307 * phase) * env * 26000.0);
    }
    crosspad::Zone z;
    z.pcm = d;
    z.length = frames;
    z.rootMidi = kDefaultRoot;
    z.rate = (float)rate / (float)engineRate;
    return bank->addZone(z) ? bank.release() : nullptr;
}

/// For the zones that do not say their note: it is heard out of them.
crosspad::IFft& fft() {
    crosspad::FftMemory mem;
#if defined(ESP_PLATFORM)
    mem.alloc = [](size_t n, size_t align) { return heap_caps_aligned_alloc(align, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); };
#else
    mem.alloc = [](size_t n, size_t) { return std::malloc(n); };
#endif
    mem.free = psramFree;
    return crosspad::createFft(mem);
}

constexpr uint32_t kNoteLeast = 64 * 1024;

/// What an instrument may take: its share, or in a full memory a part of what a pad's sound may.
uint32_t noteRoom() {
    return std::max(budget(kNoteBudget), budget(256 * 1024, kPadReserve));
}

/// A WAV as an instrument of one zone, mono, from its start to @p room bytes; its note heard out of it.
crosspad::SampleBank* wavBank(const std::string& path, uint32_t engineRate, uint32_t room, bool& cut, std::string& why) {
    std::unique_ptr<WavFile> f(new (std::nothrow) WavFile());
    if (!f || !openWav(path, *f, &why)) return nullptr;
    const uint32_t frames = std::min<uint32_t>(f->frames, room / sizeof(int16_t));
    if (!frames) { why = "nothing in it"; return nullptr; }
    cut = frames < f->frames;
    constexpr uint32_t kPiece = 4096;
    why = "not enough memory";
    std::unique_ptr<crosspad::SampleBank> bank(new (std::nothrow) crosspad::SampleBank(workAlloc, psramFree));
    int16_t* pcm = bank ? bank->allocPcm(frames) : nullptr;
    /* The pieces are read here, and the pitch is looked for in it afterwards. */
    const size_t work = std::max<size_t>(kPiece * 2 * sizeof(int16_t), crosspad::kPitchScratchFloats * sizeof(float));
    std::unique_ptr<void, void (*)(void*)> hold(pcm ? workAlloc(work) : nullptr, psramFree);
    if (!hold) return nullptr;
    auto* piece = static_cast<int16_t*>(hold.get());
    int32_t peak = 0;
    for (uint32_t at = 0; at < frames;) {
        const uint32_t got = readFrames(*f, readFileAt, at, std::min(kPiece, frames - at), piece);
        if (!got) { why = "cannot read it"; return nullptr; }
        for (uint32_t i = 0; i < got; ++i) {
            const int32_t v = f->channels == 2 ? (piece[i * 2] + piece[i * 2 + 1]) / 2 : piece[i];
            pcm[at + i] = (int16_t)v;
            peak = std::max(peak, std::abs(v));
        }
        at += got;
        vTaskDelay(1);
    }
    crosspad::Zone z;
    z.pcm = pcm;
    z.length = frames;
    z.rate = (float)f->rate / (float)engineRate;
    z.gain = peak ? std::min(crosspad::kNormalizeMaxGain, crosspad::kNormalizePeak * 32767.0f / (float)peak) : 1.0f;
    crosspad::PitchResult pr;
    z.rootMidi = crosspad::detectPitch(fft(), pcm, frames, f->rate, pr, static_cast<float*>(hold.get())) ? pr.midi : 60.0f;   // no note in it: C4
    std::printf("[BeatFlow] %s: root %.1f\n", path.c_str(), (double)z.rootMidi);
    if (!bank->addZone(z)) { why = "cannot play it"; return nullptr; }
    why.clear();
    return bank.release();
}

} // namespace

// ── the task ─────────────────────────────────────────────────────────────

bool Worker::start(BeatPlayer& player) {
    if (task_) return true;
    player_ = &player;
    if (!startPool()) std::printf("[BeatFlow] no memory to stream from the card\n");
    src_.setRead(kStreamRead);
    looks_[0] = std::make_unique<Look>();
    player.sampler().setCard(&s_pool, growPool);
    for (uint8_t t : {kDrums, kSample}) {
        stores_[t].bind(&src_, [](size_t n, void*) { return psramAllocLeaving(n, s_headReserve); }, [](void* p, void*) { psramFree(p); }, nullptr);
        sounds_[t].store = &stores_[t];
        sounds_[t].pads = &player.sampler();
        player.sampler().setStore(t, &stores_[t]);
    }
    s_streamed = &player.sampler();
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
#if defined(ESP_PLATFORM)
    audio_bg_set_pass([] { s_streamed->serviceStreams(); });
    audio_rt_set_overload_hook([](bool over) { s_streamed->setOverloaded(over); });
#endif
    return true;
}

void Worker::taskEntry(void* self) { static_cast<Worker*>(self)->run(); }

void Worker::post(uint32_t bit) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    pending_ |= bit;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    if (task_) xTaskNotifyGive((TaskHandle_t)task_);
}

void Worker::stream() {
    if (s_streamed) s_streamed->serviceStreams();
}

void Worker::scanLists() { post(kJobScan); }

void Worker::browse(const std::string& folder) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqBrowse_ = folder;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobBrowse);
}

void Worker::loadKit(int index) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqKit_ = index;
    for (auto& q : req_)
        if (q) q->edited = 0;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobKit);
}

void Worker::loadPad(uint8_t pad, const std::string& path, bool take, bool mic) {
    if (pad >= kPads) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqPads_.push_back(PadJob{pad, path, take, mic});
    for (auto& q : req_)
        if (q) q->edited &= (uint16_t)~(1u << pad);
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobPad);
}

/// Under lock_: what is asked of @p seq, nullptr without memory.
Worker::SeqReq* Worker::reqOf(uint8_t seq) {
    if (seq >= kSeqs) return nullptr;
    if (!req_[seq]) req_[seq].reset(new (std::nothrow) SeqReq());
    return req_[seq].get();
}

void Worker::editPad(uint8_t seq, uint8_t pad, uint32_t rev, const PadEdit& edit) {
    if (pad >= kPads) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (SeqReq* q = reqOf(seq)) {
        q->edit[pad] = edit;
        q->editRev[pad] = rev;
        q->edited |= (uint16_t)(1u << pad);
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobEdit);
}

void Worker::editSlice(uint8_t seq, uint8_t slice, uint32_t rev, const SliceEdit& edit) {
    if (slice >= kPads) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (SeqReq* q = reqOf(seq)) {
        q->slice[slice] = edit;
        q->sliceRev[slice] = rev;
        q->sliced |= (uint16_t)(1u << slice);
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobSlice);
}

void Worker::setTone(uint8_t seq, const Tone& tone) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (SeqReq* q = reqOf(seq)) {
        q->tone = tone;
        q->toneAll = true;
        q->toned = 0;
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobTone);
}

void Worker::setSliceTones(uint8_t seq, uint16_t which, uint32_t rev, const Tone (&tones)[kPads]) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (SeqReq* q = reqOf(seq)) {
        if (q->tonedRev != rev) q->toned = 0;
        for (int i = 0; i < kPads; ++i)
            if (which & (1u << i)) q->sliceTone[i] = tones[i];
        q->toned |= which;
        q->tonedRev = rev;
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobSliceTone);
}

/* What was asked of @p from and is not done yet is asked of @p to as well;
 * what was asked of @p to was of what it is no more. */
void Worker::copySound(uint8_t from, uint8_t to) {
    if (from >= kSeqs || to >= kSeqs || from == to) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    req_[to].reset(req_[from] ? new (std::nothrow) SeqReq(*req_[from]) : nullptr);
    reqCopies_.push_back(Copy{from, to});
    player_->sampler().follow(to, from);
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobCopy);
}

void Worker::keepSound(uint8_t seq) {
    if (seq >= kSeqs) return;
    copySound(seq, 0);
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    for (int s = 1; s < kSeqs; ++s) req_[s].reset();
    reqCopies_.push_back(Copy{0, kSeqs});
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobCopy);
}

void Worker::tryTone(uint8_t seq, const Tone& tone, uint8_t slice) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqTryTone_ = tone;
    reqTry_ = slice;
    reqTrySeq_ = seq;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobTry);
}

void Worker::endTrial() {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqTry_ = -1;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobTry);
}

void Worker::beatTaken(uint32_t rev) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (view_.openedRev == rev) {
        view_.opened.reset();
        view_.openedMeta.reset();
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

void Worker::inspect(uint8_t seq, uint8_t track, uint8_t pad) {
    if (pad >= kPads) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqInspect_ = pad;
    reqInspectTrack_ = track;
    reqInspectSeq_ = seq;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(kJobInspect);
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
    reqNotes_[track == kBass ? 0 : 1].clear();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(track == kBass ? kJobBass : kJobPitch);
}

void Worker::loadNotes(uint8_t track, const std::string& path, bool take, bool mic) {
    if (!isMelodic(track)) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqNotes_[track == kBass ? 0 : 1] = path;
    reqNoteTake_[track == kBass ? 0 : 1] = take;
    reqNoteMic_[track == kBass ? 0 : 1] = mic;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    post(track == kBass ? kJobBass : kJobPitch);
}

void Worker::loadSample(const std::string& path, bool mic) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqSample_ = path;
    reqSampleMic_ = mic;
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

void Worker::freeze(uint8_t track, uint8_t seq, const BeatMeta& meta) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    reqMeta_ = meta;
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
    if (moved) out = view_;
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
    const std::string said = short_.empty() ? message : message.empty() ? short_ : message + "   " + short_;
    short_.clear();
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.busy.clear();
    view_.progress = 0;
    if (!said.empty()) {
        view_.message = said;
        ++view_.messageRev;
    }
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    std::printf("[BeatFlow] %s\n", said.empty() ? "done" : said.c_str());
}

/* What the board starts with: the beat last saved or opened, else the
 * first drum kit, the first 808 and the first instrument -- a beat ready to
 * play into. */
void Worker::doBoot() {
    const std::string root = beatsRoot();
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
    const std::string left = beatsRoot() + "/.edit";       // copies of a run the power ended
    crosspad::getFileSystem().forEach(left, [&](const char* name, bool isDir) {
        if (!isDir && !std::strncmp(name, "fx", 2)) fxOld_.push_back(left + "/" + name);
        return true;
    });
    cleanEdits();
    doScan();
    doBoot();
    for (;;) {
        ulTaskNotifyTake(pdTRUE, dirty_ ? pdMS_TO_TICKS(100) : portMAX_DELAY);
        sweep();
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
            const uint8_t inspected = reqInspect_, inspectedOn = reqInspectTrack_, inspectedIn = reqInspectSeq_;
            std::unique_ptr<SeqReq> asked[kSeqs];
            for (int s = 0; s < kSeqs; ++s) asked[s] = std::move(req_[s]);
            std::vector<Copy> copies;
            copies.swap(reqCopies_);
            const Tone tryTone = reqTryTone_;
            const uint8_t triedIn = reqTrySeq_;
            const int tried = reqTry_;
            const bool sampleMic = reqSampleMic_;
            const bool bassTake = reqNoteTake_[0], pitchTake = reqNoteTake_[1], bassMic = reqNoteMic_[0], pitchMic = reqNoteMic_[1];
            const std::string bassFile = reqNotes_[0], pitchFile = reqNotes_[1];
            const std::string sample = reqSample_, folder = reqFolder_, browse = reqBrowse_;
            BeatMeta meta;
            if (jobs & (kJobSave | kJobExport | kJobFreeze)) meta = std::move(reqMeta_);
            const bool quiet = reqQuiet_;
            const uint8_t seq = reqSeq_;
            const uint8_t fTrack = reqFreezeTrack_, fSeq = reqFreezeSeq_;
            xSemaphoreGive((SemaphoreHandle_t)lock_);
            if (!jobs) break;
            for (const Copy& c : copies) doCopy(c);
            /* A beat opened brings its own sounds: what was asked before it is
             * moot, but for saving the one it takes the place of. */
            if (jobs & kJobOpen) {
                if (jobs & kJobSave) doSave(meta, quiet);
                doOpen(folder);
                if (jobs & kJobBrowse) doBrowse(browse);
                continue;
            }
            if (jobs & kJobBrowse) doBrowse(browse);     // first: somebody waits for it with a list open
            if (jobs & kJobScan) doScan();
            if (jobs & kJobKit) doLoadKit(kit);
            for (const PadJob& p : pads) doLoadPad(p, baseName(p.path));
            for (uint8_t s = 0; s < kSeqs; ++s)
                for (uint8_t p = 0; asked[s] && p < kPads; ++p) {
                    if (!(asked[s]->edited & (1u << p)) || asked[s]->editRev[p] != view_.padRev[p]) continue;
                    look(s).edits[p] = asked[s]->edit[p];
                    rebuildPad(s, p);
                }
            if (jobs & kJobBass) bassFile.empty() ? (void)doLoadInstrument(kBass, bass) : doLoadNotes(kBass, bassTake ? noteTake(bassFile, bassMic) : bassFile, bassTake && bassMic);
            if (jobs & kJobPitch) pitchFile.empty() ? (void)doLoadInstrument(kPitch, pitch) : doLoadNotes(kPitch, pitchTake ? noteTake(pitchFile, pitchMic) : pitchFile, pitchTake && pitchMic);
            if (jobs & kJobClear) doClearSample();
            if (jobs & kJobSample) doLoadSample(sampleMic ? cleanMic(sample) : sample, nullptr, view_.chopMode);
            if (jobs & kJobChop) doRechop(mode);
            if ((jobs & kJobCut) && cut) doMoveCut(slice, cut);
            if (jobs & kJobHand) doSetCuts(hand);
            for (uint8_t s = 0; s < kSeqs; ++s) {
                if (!asked[s]) continue;
                const SeqReq& q = *asked[s];
                for (uint8_t i = 0; i < kPads; ++i)
                    if ((q.sliced & (1u << i)) && q.sliceRev[i] == view_.cutsRev) doEditSlice(s, i, q.slice[i]);
                if (q.toneAll) doToneAll(s, q.tone);
                if (q.toned && q.tonedRev == view_.cutsRev) doSliceTones(s, q.toned, q.sliceTone);
            }
            if (jobs & kJobTry) tried >= 0 ? doTry(triedIn, tryTone, (uint8_t)tried) : doEndTrial();
            if (jobs & kJobInspect) doInspect(inspectedIn, inspectedOn, inspected);
            if (jobs & kJobSave) doSave(meta, quiet);
            if (jobs & kJobExport) doExport(meta, seq);
            if (jobs & kJobRelease) doRelease();
            if (jobs & kJobFreeze) doFreeze(meta, fTrack, fSeq);
        }
    }
}

// ── what the engines play ────────────────────────────────────────────────

/* As Studio changes a kit under a performance: the pad is the new one from
 * its next hit, what sounds plays its old sample out. The caller sweeps once
 * the pads it has built are all named. */
void Worker::setPad(uint8_t seq, uint8_t track, uint8_t pad, const crosspad::KitPad& next) {
    player_->sampler().setPad(track, pad, next, seq);
    dirty_ = true;
}

/// ... in every sequence.
void Worker::setPads(uint8_t track, uint8_t pad, const crosspad::KitPad& next) {
    for (uint8_t s = 0; s < kSeqs; ++s)
        if (looks_[s]) setPad(s, track, pad, next);
}

// ── the sequences' own ───────────────────────────────────────────────────

/// @p seq sounds as @p from and has its own from there; false without memory: it goes on as @p from does.
bool Worker::addLook(uint8_t seq, uint8_t from) {
    if (seq == from) return true;
    if (!looks_[seq]) looks_[seq].reset(new (std::nothrow) Look());
    player_->sampler().follow(seq, from);
    if (!looks_[seq] || !player_->sampler().own(seq)) {
        looks_[seq].reset();
        return false;
    }
    if (looks_[from]) *looks_[seq] = *looks_[from];
    dirty_ = true;
    return true;
}

/// The first sequence's alone is left.
void Worker::dropLooks() {
    for (uint8_t s = 1; s < kSeqs; ++s) {
        looks_[s].reset();
        player_->sampler().disown(s);
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    for (uint8_t s = 1; s < kSeqs; ++s) view_.look[s] = View::Look{};
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    dirty_ = true;
}

void Worker::doCopy(const Copy& c) {
    if (trial_.file) doEndTrial();           // only what is applied is copied
    if (c.to == kSeqs) dropLooks();
    else if (!addLook(c.to, c.from)) done(std::string("not enough memory: ") + (char)('A' + c.to) + " sounds as " + (char)('A' + c.from));
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (c.to < kSeqs) view_.look[c.to] = view_.look[c.from];
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    showTones();
}

void Worker::sweep() {
    if (!dirty_) return;
    dirty_ = false;
    for (uint8_t t : {kDrums, kSample}) dirty_ = !player_->sampler().sweep(t) || dirty_;
    if (!dirty_) cleanEdits();
}

/// @p track silenced and the heads it no longer plays given back, so others fit.
void Worker::makeRoom(uint8_t track) {
    StudioSampler& s = player_->sampler();
    s.hush(track);
    for (int i = 0; i < 100 && (!s.sweep(track) || (track == kSample && s.wholeBusy())); ++i) vTaskDelay(pdMS_TO_TICKS(5));
}

void Worker::setBank(uint8_t track, crosspad::SampleBank* bank, const crosspad::InstrumentParams& p) {
    crosspad::SampleBank* old = sounds_[track].bank;
    const bool safe = player_->sampler().setBank(track, bank, p);
    sounds_[track].bank = bank;
    sounds_[track].notes = p;
    if (safe) delete old;
    else if (old) std::printf("[BeatFlow] the render never let go of an instrument: %u kB left behind\n", (unsigned)(old->bytes() / 1024));
}

/* Every sequence's slices. Those that play the same file share their heads; as
 * many files as there are share the memory. False when there was not enough of
 * it: a slice left without then sounds as in the first sequence. */
bool Worker::publishSlices() {
    if (!sampleFile_) return true;
    const PadRoom room;
    const int n = view_.slices.count;
    std::unique_ptr<crosspad::KitPad[]> next(new (std::nothrow) crosspad::KitPad[kPads]);
    if (!next || !n) return false;
    std::vector<const void*> files;          // what is played: the sample, renders of it
    int own = 0;
    for (const auto& l : looks_) {
        if (!l) continue;
        if (std::find(files.begin(), files.end(), l->toned.get()) == files.end()) files.push_back(l->toned.get());
        for (int p = 0; p < n; ++p) own += l->sliceTones.has(p) || l->sliceEdits[p].edit.any();
    }
    const uint32_t parts = (uint32_t)files.size() + (uint32_t)(own + n - 1) / (uint32_t)n;
    std::string lacking;
    auto build = [&](bool last) {
        lacking.clear();
        const uint32_t held = (uint32_t)stores_[kSample].stats().headBytes;
        const uint32_t each = std::min(kSampleBudget, budget(kSampleBudget, kPadReserve) + held) / parts;
        for (uint8_t s = 0; s < kSeqs; ++s) {
            if (!looks_[s]) continue;
            const Look& l = *looks_[s];
            bool all = slicePads(stores_[kSample], src_, played(s).path, view_.slices, each, next.get()) >= n;
            for (uint8_t p = 0; p < n; ++p) {
                if (l.sliceEdits[p].any() || l.sliceTones.has(p) || trying(s, p)) {
                    crosspad::KitPad kp;
                    if (composeSlice(s, p, kp)) next[p] = kp;
                    else all = false;
                }
                if (!next[p].playable() && last && s) next[p] = player_->sampler().padNow(kSample, p);
            }
            if (!all) lacking += (lacking.empty() ? "" : ", ") + std::string(1, (char)('A' + s));
            /* All of them named before any head is given back: a sweep between two
             * would free the ones built for the pads still to come. */
            for (uint8_t p = 0; p < kPads; ++p) setPad(s, kSample, p, next[p]);
        }
    };
    build(false);
    if (!lacking.empty()) {                  // a moment's silence rather than a slice without its sound
        for (uint8_t p = 0; p < kPads; ++p) setPads(kSample, p, crosspad::KitPad{});
        makeRoom(kSample);
        build(true);
        if (!lacking.empty()) short_ = "memory full: slices of " + lacking + " not all as set";
    }
    sweep();
    return lacking.empty();
}

// ── the card, a folder at a time ─────────────────────────────────────────

void Worker::doBrowse(const std::string& folder) {
    constexpr size_t kMost = 600;
    crosspad::IFileSystem& fs = crosspad::getFileSystem();
    std::vector<ListEntry> dirs, files;
    if (folder.empty()) {
        const std::string sd = crosspad::kitFsPath("/");
        const std::string root = sd.size() > 1 && sd.back() == '/' ? sd.substr(0, sd.size() - 1) : sd;
        static constexpr const char* kPlaces[][2] = {
            {"/SAMPLES", "SAMPLES"}, {"/crosspad/samples", "SAMPLES (crosspad)"}, {"/BEATS/SAMPLES", "SAMPLES (BEATS)"},
            {"/crosspad/recordings", "Recordings"}, {"/crosspad/drums", "Drum kits"}, {"/crosspad/kits", "Kits"},
            {"/crosspad/slicer", "Slicer kits"}, {"/crosspad/pitchplay", "Pitch Play instruments"}};
        for (const auto& at : kPlaces)
            if (fs.isDir((root + at[0]).c_str())) dirs.push_back(ListEntry{root + at[0], at[1], true});
        dirs.push_back(ListEntry{root, "The whole card", true});
    } else {
        /* A kit's folder holds its SAMPLES and nothing to hear beside: straight in. */
        std::string at = folder;
        for (int depth = 0; depth < 2; ++depth) {
            dirs.clear();
            fs.forEach(at, [&](const char* name, bool isDir) {
                if (name[0] == '.' || !std::strcmp(name, "System Volume Information")) return true;
                if (isDir) {
                    std::string shown = name;
                    std::replace(shown.begin(), shown.end(), '_', ' ');
                    dirs.push_back(ListEntry{at + "/" + name, shown, true});
                } else if (isWav(name)) {
                    files.push_back(ListEntry{at + "/" + name, baseName(name)});
                }
                return dirs.size() + files.size() < kMost;
            });
            if (!files.empty() || dirs.size() != 1 || lower(dirs[0].name) != "samples") break;
            at = dirs[0].path;
        }
        auto byName = [](const ListEntry& a, const ListEntry& b) { return before(a.name, b.name); };
        std::sort(dirs.begin(), dirs.end(), byName);
        std::sort(files.begin(), files.end(), byName);
    }
    dirs.insert(dirs.end(), files.begin(), files.end());
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.folderEntries.set(std::move(dirs));
    view_.browsed = folder;
    ++view_.browseRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

// ── lists ────────────────────────────────────────────────────────────────

void Worker::doScan() {
    setBusy("looking for kits");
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
    drumKits.push_back(ListEntry{"", "EMPTY KIT"});   // sixteen pads to record and pick for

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
    view_.kits.set(std::move(drumKits));
    view_.basses.set(std::move(basses));
    view_.pitches.set(std::move(pitches));
    view_.samples.set(std::move(samples));
    view_.beats.set(std::move(beats));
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
    setBusy("loading the kit");
    std::unique_ptr<crosspad::KitInfo> kit(new (std::nothrow) crosspad::KitInfo());
    crosspad::IKitManager* km = crosspad::getKitManager();
    if (!kit || (!e.path.empty() && (!km || !km->readKitCopy(e.path, *kit)))) {
        done("cannot read kit " + e.name);
        return false;
    }
    std::unique_ptr<crosspad::TakeSpec> spec(new (std::nothrow) crosspad::TakeSpec());
    if (!spec || (!e.path.empty() && !crosspad::buildTakeSpec(*kit, index, *spec))) {
        done("cannot read kit " + e.name);
        return false;
    }
    kit.reset();
    crosspad::SampleStore& store = stores_[kDrums];
    const uint32_t head = planHeads(src_, *spec, std::min(kDrumBudget, budget(kDrumBudget) + (uint32_t)store.stats().headBytes));
    sounds_[kDrums].voices = spec->voiceCap;
    player_->sampler().setVoices(kDrums, spec->voiceCap);
    int loaded = 0;
    const PadRoom room;                      // planned for more, but a pad late to be freed must not cost the next its sound
    for (uint8_t p = 0; p < kPads; ++p) {
        const crosspad::TakePad& tp = spec->pads[p];
        crosspad::KitPad kp;
        if (buildPad(store, src_, *spec, p, head, kp) < tp.layerCount) {
            makeRoom(kDrums);                // the kit before may still sound, and hold its heads
            buildPad(store, src_, *spec, p, head, kp);
        }
        loaded += kp.playable();
        setPads(kDrums, p, kp);
        sweep();
        own_[p].reset();
        newSound(p);
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.progress = (uint8_t)((p + 1) * 100 / kPads);
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    }
    kitPath_ = e.path;
    spec_ = std::move(spec);
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.ownPads = 0;
    ++view_.padsRev;
    view_.kit = index;
    view_.kitName = e.name;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    char msg[96];
    std::snprintf(msg, sizeof msg, "kit %s: %d pads", e.name.c_str(), loaded);
    done(msg);
    return loaded > 0;
}

/// Pad @p p without a sound: the kit's own does not come back until a kit is loaded.
void Worker::doEmptyPad(uint8_t p) {
    setPads(kDrums, p, crosspad::KitPad{});
    sweep();
    own_[p].reset();
    padFrom_[p].clear();
    newSound(p);
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.ownPads |= (uint16_t)(1u << p);
    view_.padName[p] = "-";
    ++view_.padsRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

/* A take from the mics, cleaned to a file beside it (REC_001_CLEAN.wav): what
 * was recorded stays on the card as it was. Its path back when that fails. */
std::string Worker::cleanMic(const std::string& path) {
    micNote_ = "";
    setBusy("cleaning the mic");
    std::unique_ptr<WavFile> f(new (std::nothrow) WavFile());
    if (!f || !openWav(path, *f)) return path;       // who loads it says why
    const std::string clean = path.substr(0, path.size() - 4) + "_CLEAN.wav";
    MicCleaned how;
    int said = -10;
    if (!room_) room_.reset(new (std::nothrow) MicRoom());
    if (!room_) return path;
    // What it knows was heard at the gain of that take.
    if (const crosspad::IInputGain* g = crosspad::getPlatformServices().inputGain) {
        const float by = std::pow(10.0f, (g->gainDb(0) - roomGainDb_) / 10.0f);
        room_->one.scale(by);
        room_->two.scale(by);
        roomGainDb_ = g->gainDb(0);
    }
    const bool ok = cleanMicTake(*f, (clean + ".part").c_str(), fft(), {workAlloc, psramFree}, *room_, how, [&](int percent) {
        vTaskDelay(1);
        if (percent < said + 10) return;
        said = percent;
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.progress = (uint8_t)percent;
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    });
    std::printf("[BeatFlow] mic: %s, noise %.0f dBFS%s, %s, level %+.0f dB\n", ok ? "cleaned" : "not cleaned", (double)how.noiseDb,
                how.remembered ? " taken down as remembered" : how.denoised ? " taken down" : " left", how.mono ? "mono" : "stereo", (double)(20.0f * std::log10(how.gain)));
    if (how.clipped) micNote_ = " - TOO LOUD, turn GAIN down";
    if (ok && swapIn(clean)) return clean;
    crosspad::getFileSystem().remove((clean + ".part").c_str());
    return path;
}

/// A sound of the pad's own; the rest of the kit plays on.
bool Worker::doLoadPad(const PadJob& job, const std::string& name, bool keepEdit) {
    const uint8_t p = job.pad;
    if (job.path.empty()) {
        doEmptyPad(p);
        return true;
    }
    const std::string path = job.mic ? cleanMic(job.path) : job.path;
    setBusy("loading the pad");
    std::unique_ptr<OwnPad> c(new OwnPad());
    src_.forget(path);          // the file may be a new one under an old name
    std::string why;
    if (!openWav(path, c->file, &why)) {
        done("pad " + std::to_string(p + 1) + ": " + why);
        return false;
    }
    Trim t;
    t.end = c->file.frames;
    if (job.take) {
        Peaks peaks;
        if (readPeaks(c->file, peaks, 64)) t = trimTake(peaks);
    }
    c->start = t.start;
    c->end = t.end;
    c->gain = t.gain;
    crosspad::KitPad kp;
    for (uint8_t s = 0; s < kSeqs; ++s) {
        if (!looks_[s] || (s && !keepEdit)) continue;
        if (!composePad(s, p, c.get(), keepEdit ? looks_[s]->edits[p] : PadEdit{}, kp)) {
            done("pad " + std::to_string(p + 1) + ": not enough memory");
            return false;
        }
        if (keepEdit) setPad(s, kDrums, p, kp);
    }
    if (!keepEdit) setPads(kDrums, p, kp);
    sweep();
    if (!keepEdit) newSound(p);
    own_[p] = std::move(c);
    padFrom_[p] = job.take ? std::string() : job.path;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.ownPads |= (uint16_t)(1u << p);
    view_.padName[p] = name;
    ++view_.padsRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    done("pad " + std::to_string(p + 1) + ": " + name + (job.mic ? micNote_ : ""));
    return true;
}

/// Pad @p p has another sound: what was edited was of the one before.
void Worker::newSound(uint8_t p) {
    for (auto& l : looks_) {
        if (!l) continue;
        l->edits[p] = PadEdit{};
        l->copies[p].reset();
        l->stale &= (uint16_t)~(1u << p);
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    ++view_.padRev[p];
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

/// The copies nothing plays any more, off the card.
void Worker::cleanEdits() {
    if (fxOld_.empty()) return;
    const std::string dir = beatsRoot() + "/.edit";
    forgetFiles(dir);
    for (const std::string& f : fxOld_) {
        src_.forget(f);
        if (inMemory(f.c_str())) dropMemoryFile(f.c_str());
        else crosspad::getFileSystem().remove(f.c_str());
    }
    fxOld_.clear();
}

/* A pad as it is edited, out of its own sound or the kit's layers: the trim, the
 * gain and the choke are played, filters and reverse are rendered to a copy of
 * the part that plays, as the Sampler does. */
bool Worker::composePad(uint8_t seq, uint8_t p, const OwnPad* own, const PadEdit& edit, crosspad::KitPad& out) {
    const PadRoom room;
    crosspad::SampleStore& store = stores_[kDrums];
    const crosspad::TakePad* tp = spec_ ? &spec_->pads[p] : nullptr;
    std::vector<std::string> copies;
    auto build = [&]() -> bool {
        out = crosspad::KitPad{};
        if (!own && (!tp || tp->synth || !edit.any())) {
            const bool all = tp && buildPad(store, src_, *spec_, p, padHead(), out) >= tp->layerCount;
            if (edit.choke >= 0) out.choke = (uint8_t)edit.choke;
            return all;
        }
        crosspad::SampleFx fx;
        if (own) {
            out.gain = own->gain;
        } else {
            out.gain = crosspad::SamplerKit::volumeToGain(tp->volume);
            out.pan = crosspad::SamplerKit::panToBalance(tp->pan + 64);
            out.semitones = tp->pitch;
            out.roundRobin = tp->cycle;
            if (tp->attack) out.attackMs = (float)tp->attack;
            fx.hpHz = tp->hp;
            fx.lpHz = tp->lp;
            fx.reverse = tp->reverse;
        }
        if (edit.fx) {
            fx.hpHz = edit.hp;
            fx.lpHz = edit.lp;
            fx.reverse = edit.reverse;
        }
        out.choke = (uint8_t)(edit.choke >= 0 ? edit.choke : tp ? tp->choke & 0x07 : 0);
        float peak = 0;
        const int layers = own ? 1 : tp->layerCount;
        std::unique_ptr<WavFile> f(new (std::nothrow) WavFile());
        for (int i = 0; f && i < layers && out.layerCount < crosspad::KitPad::kMaxLayers; ++i) {
            uint32_t from, to, base = 0, top;
            if (own) {
                *f = own->file;
                from = base = own->start;
                to = top = own->end;
            } else {
                const crosspad::TakeLayer& l = spec_->layers[tp->firstLayer + i];
                if (!openWav(crosspad::kitFsPath(crosspad::takeLayerLogical(spec_->kitPath, l)), *f)) continue;
                top = f->frames;
                from = l.start < top ? l.start : 0;
                to = l.end && l.end < top ? l.end : top;
            }
            if (edit.trim && base + edit.start < top) {
                from = base + edit.start;
                to = edit.end ? std::min(top, base + edit.end) : top;
            }
            if (to <= from) to = top;
            if (edit.norm) peak = std::max(peak, peakOf(*f, from, to));
            std::string path = f->path;
            bool whole = to >= f->frames;
            if (fx.any()) {
                const std::string dir = beatsRoot() + "/.edit";
                crosspad::getFileSystem().makeDir(beatsRoot().c_str());
                crosspad::getFileSystem().makeDir(dir.c_str());
                path = dir + "/fx" + std::to_string(++fxCount_) + ".wav";
                copies.push_back(path);
                if (!renderWav(*f, from, to, fx, path.c_str(), [] { vTaskDelay(1); })) return false;
                from = 0;
                whole = true;
            }
            crosspad::KitPad one;
            if (!filePad(store, src_, path.c_str(), from, whole ? 0 : to, padHead(), one)) return false;
            out.layers[out.layerCount++] = one.layers[0];
        }
        if (edit.norm && peak > 0) out.gain = (own ? 1.0f : out.gain) * std::min(crosspad::kNormalizeMaxGain, 0.966f / peak);
        return out.layerCount > 0;
    };
    bool ok = build();
    if (!ok) {                               // sounds let go of may still hold their heads
        makeRoom(kDrums);
        fxOld_.insert(fxOld_.end(), copies.begin(), copies.end());
        copies.clear();
        ok = build();
    }
    std::shared_ptr<Files> made;
    if (!copies.empty()) {
        made = std::make_shared<Files>(*this);
        made->path.swap(copies);
    }
    if (ok) look(seq).copies[p] = made;      // else they go with it
    return ok;
}

/// Pad @p p of @p seq out of what it has and its edit, from its next hit.
bool Worker::rebuildPad(uint8_t seq, uint8_t p) {
    if (!own_[p] && (view_.ownPads & (1u << p))) return true;     // emptied: nothing to edit
    Look& l = look(seq);
    const uint16_t bit = (uint16_t)(1u << p);
    crosspad::KitPad kp;
    bool ok = false;
    for (uint8_t s = 0; s < kSeqs && !ok; ++s) {                  // another sequence has it so already
        const Look* o = looks_[s].get();
        if (!o || o == &l || (o->stale & bit) || !(o->edits[p] == l.edits[p])) continue;
        kp = player_->sampler().padNow(kDrums, p, s);
        l.copies[p] = o->copies[p];
        ok = true;
    }
    if (!ok) {
        if (l.edits[p].fx) setBusy("editing the pad");
        ok = composePad(seq, p, own_[p].get(), l.edits[p], kp);
    }
    l.stale = (uint16_t)(ok ? l.stale & ~bit : l.stale | bit);
    if (ok) {
        setPad(looks_[seq] ? seq : 0, kDrums, p, kp);
        sweep();
    }
    done(ok ? "" : "pad " + std::to_string(p + 1) + ": could not be edited, memory or card full");
    return ok;
}

/// The highest level of frames [start, end), 0..1.
float Worker::peakOf(const WavFile& f, uint32_t start, uint32_t end) {
    Peaks peaks;
    if (!readPeaks(f, peaks, 256, start, end)) return 0;
    const auto top = std::max_element(peaks.level.begin(), peaks.level.end());
    return top == peaks.level.end() ? 0 : (float)*top / 32767.0f;
}

void Worker::doInspect(uint8_t seq, uint8_t track, uint8_t p) {
    std::unique_ptr<WavFile> f(new (std::nothrow) WavFile());
    PadEdit as;                              // as the pad comes
    uint32_t from = 0, to = 0;
    const crosspad::TakePad* tp = spec_ && track == kDrums ? &spec_->pads[p] : nullptr;
    as.choke = tp ? (int8_t)(tp->choke & 0x07) : 0;
    if (track == kSample) {
        as.choke = 1;                        // one slice at a time
        if (f && sampleFile_ && p < view_.slices.count && sliceSource(seq, p, *f, from)) to = from + view_.slices.endOf(p) - view_.slices.start[p];
    } else if (f && own_[p]) {
        *f = own_[p]->file;
        from = own_[p]->start;
        to = own_[p]->end;
    } else if (f && tp && !tp->synth && tp->layerCount && !(view_.ownPads & (1u << p))) {
        const crosspad::TakeLayer& l = spec_->layers[tp->firstLayer];
        if (openWav(crosspad::kitFsPath(crosspad::takeLayerLogical(spec_->kitPath, l)), *f)) {
            to = f->frames;
            as.start = l.start < to ? l.start : 0;
            as.end = l.end < to ? l.end : 0;
        }
        as.hp = tp->hp;
        as.lp = tp->lp;
        as.reverse = tp->reverse;
    }
    Peaks peaks;
    const bool read = to > from && readPeaks(*f, peaks, 64, from, to);
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    auto& s = view_.padSound;
    s.track = track;
    s.pad = p;
    s.seq = seq;
    s.rev = track == kSample ? view_.sliceRev : view_.padRev[p];
    s.frames = to - from;
    s.rate = to > from && f->rate ? f->rate : 44100;
    s.own = as;
    std::memset(s.wave, 0, sizeof s.wave);
    if (read) overview(peaks, s.wave, (int)sizeof s.wave);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

/// @p path's place in @p track's list; a WAV from the card is put there first.
int Worker::noteFile(uint8_t track, const std::string& path) {
    auto& list = track == kBass ? view_.basses : view_.pitches;
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].path == path) return (int)i;
    if (path.size() < 5 || lower(path.substr(path.size() - 4)) != ".wav" || !crosspad::getFileSystem().exists(path.c_str())) return -1;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    SharedList::List more = list.all();
    more.push_back(ListEntry{path, baseName(path)});
    list.set(std::move(more));
    ++view_.listsRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    return (int)list.size() - 1;
}

/* A take to be played as notes: without the silence round it, so it answers
 * the pad at once, in a file beside it (REC_001_PITCH.wav) that the beat
 * names. What was recorded stays as it was; its path back when that fails. */
std::string Worker::noteTake(const std::string& take, bool mic) {
    const std::string path = mic ? cleanMic(take) : take, to = take.substr(0, take.size() - 4) + "_PITCH.wav";
    setBusy("loading the take");
    std::unique_ptr<WavFile> f(new (std::nothrow) WavFile());
    Peaks peaks;
    if (!f || !openWav(path, *f) || !readPeaks(*f, peaks, 64)) return path;
    const Trim t = trimTake(peaks);
    return copyWav(*f, t.start, t.end, 1.0f, f->rate, (to + ".part").c_str()) && swapIn(to) ? to : path;
}

/// A WAV from the browser; one that cannot be played does not stay in the list.
void Worker::doLoadNotes(uint8_t track, const std::string& path, bool mic) {
    auto& list = track == kBass ? view_.basses : view_.pitches;
    const size_t had = list.size();
    if (doLoadInstrument(track, noteFile(track, path), mic ? micNote_ : "") || list.size() == had) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    list.set(SharedList::List(list.begin(), list.end() - 1));
    ++view_.listsRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

/// Null with @p why when it cannot be; else @p why is what to add to its name.
crosspad::SampleBank* Worker::buildBank(const std::string& path, crosspad::InstrumentParams& params, std::string& why) {
    params = crosspad::InstrumentParams{};
    params.maxVoices = StudioSampler::kNoteVoices;
    params.releaseMs = 100.0f;
    why.clear();
    const uint32_t room = noteRoom();
    if (room < kNoteLeast) { why = "not enough memory"; return nullptr; }
    crosspad::SampleBank* bank = nullptr;
    if (path.empty()) {
        bank = synth808(player_->rate());
        if (!bank) why = "not enough memory";
        return bank;
    }
    bool cut = false;
    if (lower(path.substr(path.size() - std::min<size_t>(path.size(), 4))) == ".wav") {
        bank = wavBank(path, player_->rate(), room, cut, why);
    } else {
        std::unique_ptr<crosspad::KitInfo> kit(new (std::nothrow) crosspad::KitInfo());
        crosspad::IKitManager* km = crosspad::getKitManager();
        if (!kit || !km || !km->readKitCopy(path, *kit)) { why = "cannot read it"; return nullptr; }
        const crosspad::InstrumentSpec& ins = kit->instrument;
        params.maxVoices = std::min(ins.maxVoices, StudioSampler::kNoteVoices);
        params.attackMs = ins.attackMs;
        params.releaseMs = ins.releaseMs;
        crosspad::PitchedLoadEnv env;
        env.alloc = workAlloc;            // the zones stop at the room; what is over it is for the pitch's detection
        env.free = psramFree;
        env.engineRate = player_->rate();
        env.resolvePath = [](const std::string& kitPath, const std::string& sample) {
            return crosspad::kitFsPath(crosspad::resolveKitSamplePath(kitPath, sample));
        };
        env.log = [](const char* line) { std::printf("[BeatFlow] %s\n", line); };
        env.maxBankBytes = room;
        /* A share each: a long first zone does not leave the others out. */
        env.maxZoneFrames = (uint32_t)(room / sizeof(int16_t) / std::max<size_t>(ins.zones.size(), 1));
        env.yield = [] { vTaskDelay(1); };
        env.convertRate = false;          // played stepped by the ratio, as Studio's Pitch track
        char err[96] = "";
        crosspad::PitchedLoadReport report;
        if (!crosspad::pitchedBuildBank(*kit, env, fft(), bank, err, sizeof err, &report)) { why = err; return nullptr; }
        cut = report.truncatedZones && room < kNoteBudget;
    }
    if (bank && cut) why = " (its beginning only)";
    return bank;
}

bool Worker::doLoadInstrument(uint8_t track, int index, const char* note) {
    const auto& list = track == kBass ? view_.basses : view_.pitches;
    if (index < 0 || index >= (int)list.size()) return false;
    const ListEntry e = list[(size_t)index];
    const int n = track == kBass ? 0 : 1;
    const bool had = sounds_[track].bank != nullptr;
    setBusy(track == kBass ? "loading the 808" : "loading the instrument");
    crosspad::InstrumentParams params;
    setBank(track, nullptr, params);          // its memory first: two of them may not fit
    std::string why;
    crosspad::SampleBank* bank = buildBank(e.path, params, why);
    if (!bank) {
        std::string ignored;                  // the one before plays on
        if (had && (bank = buildBank(notePath_[n], params, ignored))) setBank(track, bank, params);
        done(e.name + ": " + why);
        return false;
    }
    setBank(track, bank, params);
    notePath_[n] = e.path;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    (track == kBass ? view_.bass : view_.pitch) = index;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    done(e.name + why + note);
    return true;
}

bool Worker::doLoadSample(const std::string& path, const Slices* cuts, ChopMode mode) {
    if (path.empty()) return false;
    setBusy("loading the sample");
    dropSample();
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
    std::unique_ptr<WavFile> f(new WavFile());
    Slices first;
    const bool ok = openWav(wav, *f, &why);
    if (ok) {
        f->frames = std::min(f->frames, kMaxSampleFrames);
        if (kitPitch) f->rate = (uint32_t)std::lround(f->rate * std::pow(2.0, kitPitch / 12.0));
        if (cuts && cuts->count && cuts->end && cuts->end <= f->frames && cuts->start[cuts->count - 1] < cuts->end) first = *cuts;
        else cuts = nullptr;
        sampleFile_ = std::move(f);
        src_.forget(wav);
        src_.setRate(wav.c_str(), sampleFile_->rate);
        for (uint8_t q = 0; q < kSeqs; ++q)
            if (looks_[q]) player_->sampler().setWhole(wav.c_str(), sampleFile_->rate, sampleFile_->frames, q);
        if (!cuts) chopEqual(sampleFile_->frames, mode == ChopMode::Equal8 ? 8 : 16, first);
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.hasSample = ok;
    view_.chopMode = mode;
    if (ok) {
        view_.slices = first;
        view_.sampleFrames = sampleFile_->frames;
        view_.sampleSeconds = (float)sampleFile_->frames / (float)sampleFile_->rate;
        view_.sampleName = name;
    } else {
        view_.slices = Slices{};
        view_.sampleFrames = 0;
        view_.sampleSeconds = 0;
        view_.sampleName.clear();
    }
    for (auto& l : view_.look) std::memset(l.wave, 0, sizeof l.wave);
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    sampleFrom_ = ok ? path : std::string();
    if (ok) {
        publishSlices();        // plays from here on; its picture and AUTO's cuts take a read of all of it
        readPeaks(*sampleFile_, peaks_, 256);
        for (uint8_t q = 0; q < kSeqs; ++q) showWave(q, peaks_);
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        if (!cuts) chop(peaks_, mode, view_.slices);
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
        if (!cuts && mode == ChopMode::Auto) publishSlices();
    }
    done(ok ? "SLICER: " + name : "SLICER: " + why);
    return ok;
}

/// The level of @p f, of its frames [start, end) when they are given, read through once; the busy line counts it.
bool Worker::readPeaks(const WavFile& f, Peaks& out, uint32_t hop, uint32_t start, uint32_t end) {
    constexpr uint32_t kPiece = 32768;    // bytes
    std::unique_ptr<uint8_t, void (*)(void*)> piece(static_cast<uint8_t*>(workAlloc(kPiece)), psramFree);
    const uint32_t frames = (end ? std::min(end, f.frames) : f.frames) - start;
    out.begin(frames, f.rate, hop);
    if (!piece) return false;
    auto* pcm = reinterpret_cast<int16_t*>(piece.get());
    const uint32_t each = kPiece / (f.channels * 2u);   // a power of two: whole hops
    for (uint32_t at = 0; at < frames;) {
        const uint32_t got = readFrames(f, readFileAt, start + at, std::min(each, frames - at), pcm);
        if (!got) return false;
        out.add(pcm, got, f.channels);
        at += got;
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.progress = (uint8_t)((uint64_t)at * 100 / frames);
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    }
    return true;
}

void Worker::dropSample() {
    for (uint8_t s = 0; s < kSeqs; ++s)
        if (looks_[s]) player_->sampler().setWhole(nullptr, 0, 0, s);
    for (uint8_t p = 0; p < kPads; ++p) setPads(kSample, p, crosspad::KitPad{});
    makeRoom(kSample);
    sampleFile_.reset();
    dropTrial();
    dropNear();
    for (uint8_t s = 0; s < kSeqs; ++s)
        if (looks_[s]) useTone(s, nullptr, Tone{});
    newCuts();
    peaks_ = Peaks{};
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    ++view_.sampleRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

void Worker::doRechop(ChopMode mode) {
    if (!sampleFile_) return;
    newCuts();
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.chopMode = mode;
    chop(peaks_, mode, view_.slices);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    publishSlices();
}

void Worker::doMoveCut(int slice, int32_t frames) {
    if (!sampleFile_) return;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    beatflow::moveCut(view_.slices, slice, frames);
    ++view_.sliceRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    publishSlices();
}

void Worker::doSetCuts(const Slices& cuts) {
    if (!sampleFile_ || !cuts.count) return;
    newCuts();
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.chopMode = ChopMode::Hand;
    view_.slices = cuts;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    publishSlices();
}

// ── SLICER: its slices edited, its sample through FX ─────────────────────

/// The next free name among the rendered copies.
std::string Worker::editFile() {
    const std::string dir = beatsRoot() + "/.edit";
    crosspad::getFileSystem().makeDir(beatsRoot().c_str());
    crosspad::getFileSystem().makeDir(dir.c_str());
    return dir + "/fx" + std::to_string(++fxCount_) + ".wav";
}

/// A file no longer played: removed once no voice reads it, when it is one of the copies.
void Worker::letGo(const std::string& path) {
    if (!inMemory(path.c_str()) && path.find("/.edit/fx") == std::string::npos) return;
    fxOld_.push_back(path);
    dirty_ = true;
}

/// New cuts: what was edited was of the ones before.
void Worker::newCuts() {
    for (auto& l : looks_) {
        if (!l) continue;
        for (int i = 0; i < kPads; ++i) {
            l->parts[i].reset();
            l->sliceFiles[i].reset();
            l->sliceEdits[i] = SliceEdit{};
        }
        l->sliceTones = SliceTones{};
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    ++view_.cutsRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    showTones();
}

/* Frames [start, start + len) of the sample through @p made: what another
 * sequence plays already, or a new file; of slice @p slice alone, or of all of
 * the sample (-1), then with its picture in @p peaks. nullptr: @p why. */
std::shared_ptr<Worker::Toned> Worker::renderedTone(const Tone& made, uint32_t start, uint32_t len, int slice, Peaks* peaks, std::string& why) {
    for (const auto& l : looks_) {
        if (!l) continue;
        const std::shared_ptr<Toned>& t = slice < 0 ? l->toned : l->sliceFiles[slice];
        if (t && t->made == made && t->start == start && t->len == len) return t;
    }
    auto t = std::make_shared<Toned>(*this);
    t->path.push_back(editFile());
    t->made = made;
    t->start = start;
    t->len = len;
    const uint32_t lead = slice < 0 ? 0 : std::min(start, sampleFile_->rate / 8);
    if (!renderTone(*sampleFile_, start, start + len, lead, made, t->path[0].c_str(), {toneAlloc, psramFree}, toneStep, this, peaks, &why) ||
        !openWav(t->path[0], t->file, &why))
        return nullptr;
    return t;
}

/* What slice @p i of @p seq is played from, its first frame at @p base: the
 * trial, the sample as all of it is played, or its own FX' file: of this slice
 * alone, and always from the original. */
bool Worker::sliceSource(uint8_t seq, uint8_t i, WavFile& f, uint32_t& base) {
    base = 0;
    if (trying(seq, i)) {
        f = *trial_.file;
        return true;
    }
    Look& l = look(seq);
    const uint32_t start = view_.slices.start[i], len = view_.slices.endOf(i) - start;
    const Tone made = l.sliceTones.of(i, l.tone).rendered();
    if (!made.any() || made == l.tone.rendered()) {
        l.sliceFiles[i].reset();
        f = made == l.tone.rendered() ? played(seq) : *sampleFile_;
        base = start;
        return true;
    }
    std::string why;
    std::shared_ptr<Toned> own = renderedTone(made, start, len, i, nullptr, why);
    if (!own) {
        std::printf("[BeatFlow] FX on slice %d: %s\n", i + 1, why.c_str());
        return false;
    }
    l.sliceFiles[i] = own;
    f = own->file;
    return true;
}

/// What every slice of @p seq sends into SPACE, and the sample played whole.
void Worker::sendsOf(uint8_t seq, uint8_t (&knob)[BeatPlayer::kSends]) {
    const Look& l = look(seq);
    for (int i = 0; i < kPads; ++i) knob[i] = (uint8_t)l.sliceTones.of(i, l.tone).v[kToneSpace];
    knob[kPads] = (uint8_t)l.tone.v[kToneSpace];
}

/* A slice as it is edited. Its trim, level and choke are played; its filters
 * and reverse are a copy of the part that plays, kept while that part is the
 * same, so turning the level does not render it again. */
bool Worker::composeSlice(uint8_t seq, uint8_t i, crosspad::KitPad& out) {
    if (!sampleFile_ || i >= view_.slices.count) return false;
    const PadRoom room;
    Look& l = look(seq);
    const PadEdit& e = l.sliceEdits[i].edit;
    const PadMix& mix = l.sliceEdits[i].mix;
    const bool tried = trying(seq, i);
    std::unique_ptr<WavFile> f(new (std::nothrow) WavFile());
    uint32_t base = 0;
    if (!f || !sliceSource(seq, i, *f, base)) return false;
    const uint32_t len = view_.slices.endOf(i) - view_.slices.start[i];
    uint32_t from = 0, to = len;
    if (e.trim && e.start < len) {
        from = e.start;
        to = e.end ? std::min(e.end, len) : len;
        if (to <= from) to = len;
    }
    from += base;
    to += base;
    if (tried) to = std::min(to, f->frames);      // the trial's file is its beginning only
    crosspad::SampleFx fx;
    if (e.fx) {
        fx.hpHz = e.hp;
        fx.lpHz = e.lp;
        fx.reverse = e.reverse;
    }
    std::shared_ptr<SlicePart> found;
    for (const auto& o : looks_) {           // its own from before, or another sequence's
        const SlicePart* q = o ? o->parts[i].get() : nullptr;
        if (q && q->from == f->path && q->start == from && q->end == to && q->fx == fx) found = o->parts[i];
    }
    if (!found) {
        found = std::make_shared<SlicePart>(*this);
        if (fx.any()) {
            found->path.push_back(editFile());
            if (!renderWav(*f, from, to, fx, found->path[0].c_str(), [] { vTaskDelay(1); })) return false;
        }
        found->from = f->path;
        found->start = from;
        found->end = to;
        found->fx = fx;
    }
    l.parts[i] = found;
    SlicePart& part = *found;
    if (e.norm && part.peak < 0) part.peak = peakOf(*f, from, to);
    const bool copied = !part.path.empty();
    const char* path = copied ? part.path[0].c_str() : f->path;
    const uint32_t start = copied ? 0 : from, end = copied || to >= f->frames ? 0 : to;
    if (!filePad(stores_[kSample], src_, path, start, end, padHead(), out)) return false;
    out.choke = (uint8_t)(e.choke >= 0 ? e.choke : 1);
    out.gain = (float)mix.level * 0.01f;
    if (e.norm && part.peak > 0) out.gain *= std::min(crosspad::kNormalizeMaxGain, 0.966f / part.peak);
    out.pan = (float)mix.pan * 0.02f;
    out.semitones = mix.semis;
    return true;
}

void Worker::doEditSlice(uint8_t seq, uint8_t i, const SliceEdit& edit) {
    if (!sampleFile_ || i >= view_.slices.count) return;
    look(seq).sliceEdits[i] = edit;
    if (edit.edit.fx) setBusy("editing the slice");
    const bool ok = rebuildSlice(seq, i);
    done(ok ? "" : "slice " + std::to_string(i + 1) + ": could not be edited, memory or card full");
}

/// Slice @p i of @p seq out of what it is now, from its next hit; all of them anew, with shorter heads, when it does not fit.
bool Worker::rebuildSlice(uint8_t seq, uint8_t i) {
    if (!looks_[seq]) seq = 0;
    crosspad::KitPad kp;
    bool ok = composeSlice(seq, i, kp);
    if (!ok) {
        makeRoom(kSample);
        ok = composeSlice(seq, i, kp);
    }
    if (!ok) return publishSlices();
    setPad(seq, kSample, i, kp);
    sweep();
    return true;
}

void Worker::doSliceTones(uint8_t seq, uint16_t which, const Tone (&tones)[kPads]) {
    if (!sampleFile_) return;
    if (!looks_[seq]) seq = 0;
    Look& l = *looks_[seq];
    doEndTrial();
    setBusy("FX on the slice");
    std::string on;
    bool ok = true, any = false;
    for (uint8_t i = 0; i < view_.slices.count; ++i) {
        if (!(which & (1u << i))) continue;
        const SliceTones was = l.sliceTones;
        l.sliceTones.set(i, tones[i], l.tone);
        if (!rebuildSlice(seq, i)) {
            l.sliceTones = was;              // it stays as it was
            ok = false;
            break;
        }
        any = any || tones[i].any();
        on += (on.empty() ? "" : ", ") + std::to_string(i + 1);
    }
    if (!ok) {
        short_.clear();                      // of what is taken back now
        publishSlices();
    }
    showTones();
    done(ok ? (any ? "FX on slice " : "as recorded: slice ") + on : "FX: memory or card full" + (on.empty() ? "" : ", only on slice " + on));
}

/// What has FX of its own, to the screen.
void Worker::showTones() {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    for (uint8_t s = 0; s < kSeqs; ++s) {
        if (!looks_[s]) continue;
        view_.look[s].tone = looks_[s]->tone;
        view_.look[s].sliceTones = looks_[s]->sliceTones;
    }
    ++view_.sliceRev;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

void Worker::showWave(uint8_t seq, const Peaks& peaks) {
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    overview(peaks, view_.look[seq].wave, (int)sizeof view_.look[seq].wave);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

/// Between two pieces of a render: how far it is, and whether it is still wanted.
bool Worker::toneStep(void* ctx, uint8_t percent) {
    auto* self = static_cast<Worker*>(ctx);
    xSemaphoreTake((SemaphoreHandle_t)self->lock_, portMAX_DELAY);
    if (!self->trying_ && self->view_.progress != percent) {
        self->view_.progress = percent;
        self->touch();
    }
    /* A slice tried is moot once another is asked for, or the FX or their sample are over. */
    const bool moot = self->trying_ && (self->pending_ & kEndsTrial);
    xSemaphoreGive((SemaphoreHandle_t)self->lock_);
    vTaskDelay(1);
    return !moot;
}

/// In @p seq the sample is played from @p file, itself through @p tone; nullptr: as it is, with no more than SPACE on it.
void Worker::useTone(uint8_t seq, std::shared_ptr<Toned> file, const Tone& tone) {
    Look& l = look(seq);
    l.toned = std::move(file);
    l.tone = tone;
    if (sampleFile_) player_->sampler().setWhole(played(seq).path, played(seq).rate, played(seq).frames, seq);
    showTones();
}

void Worker::dropTrial() {
    if (trial_.file) letGo(trial_.file->path);
    trial_.file.reset();
    trial_.slice = -1;
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.trial.slice = -1;
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

/// ... on every slice: those of their own are over.
void Worker::doToneAll(uint8_t seq, const Tone& tone) {
    if (!looks_[seq]) seq = 0;
    const SliceTones was = looks_[seq]->sliceTones;
    const Tone before = looks_[seq]->tone;
    looks_[seq]->sliceTones = SliceTones{};
    std::string why;
    dropTrial();
    dropNear();
    bool ok = doTone(seq, tone, why);
    if (!ok) looks_[seq]->sliceTones = was;
    if (!publishSlices() && ok) {            // no room for it beside what the others play
        ok = false;
        why = "not enough memory";
        short_.clear();
        doTone(seq, before, why);
        looks_[seq]->sliceTones = was;
        publishSlices();
    }
    showTones();
    done(!ok ? "FX: " + why : tone.any() ? "FX on " + view_.sampleName : "the sample as it came");
}

/// ... rendered or shared with another sequence, its picture with it; the slices are the caller's.
bool Worker::doTone(uint8_t seq, const Tone& tone, std::string& why) {
    if (!sampleFile_) return false;
    const Tone made = tone.rendered();
    if (made == look(seq).tone.rendered()) {
        look(seq).tone = tone;               // SPACE is played, not rendered
        showTones();
        return true;
    }
    std::shared_ptr<Toned> file;
    Peaks peaks;
    if (made.any()) {
        setBusy("FX on the sample");
        file = renderedTone(made, 0, sampleFile_->frames, -1, &peaks, why);
        if (!file) return false;
    }
    int twin = -1;
    for (int s = 0; s < kSeqs; ++s)
        if (s != seq && looks_[s] && looks_[s]->toned == file) twin = s;
    useTone(seq, file, tone);
    if (twin < 0) {
        showWave(seq, file ? peaks : peaks_);
        return true;
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    std::memcpy(view_.look[seq].wave, view_.look[twin].wave, sizeof view_.look[seq].wave);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    return true;
}

/* One slice, from a little before it, so its filters and echoes are as they
 * would be with all of the sample behind it. Its sound stays in memory from
 * one turn of a knob to the next, and what is made of it is played from
 * there: the card is read once and never written. */
constexpr uint32_t kTrySeconds = 2;

/// The sample's frames [first, end) in memory, for the trials; without the room for them each reads the card.
void Worker::holdNear(uint32_t first, uint32_t end) {
    if (near_.pcm && near_.first <= first && near_.first + near_.frames >= end) return;
    dropNear();
    auto* pcm = static_cast<int16_t*>(workAlloc((size_t)(end - first) * sampleFile_->channels * 2));
    if (!pcm) return;
    if (readFrames(*sampleFile_, readFileAt, first, end - first, pcm) == end - first) near_ = ToneSource{pcm, first, end - first};
    else psramFree(pcm);
}
void Worker::dropNear() {
    psramFree(const_cast<int16_t*>(near_.pcm));
    near_ = ToneSource{};
}

void Worker::doTry(uint8_t seq, const Tone& tone, uint8_t i) {
    if (!sampleFile_ || i >= view_.slices.count) return;
    if (!looks_[seq]) seq = 0;
    const int before = trial_.slice;
    const uint8_t beforeIn = trial_.seq;
    dropTrial();
    sweep();
    /* Enough of it to judge by: a slice can be as long as the sample. */
    const uint32_t rate = sampleFile_->rate, start = view_.slices.start[i], from = look(seq).sliceEdits[i].edit.trim ? look(seq).sliceEdits[i].edit.start : 0;
    const uint32_t lead = std::min(start, rate / 8), frame = sampleFile_->channels * 2u, made = 4;
    uint32_t end = std::min(view_.slices.endOf(i), start + from + kTrySeconds * rate);
    std::string why, path = kMemoryFile + std::to_string(++fxCount_);
    std::unique_ptr<WavFile> file(new (std::nothrow) WavFile());
    trying_ = true;
    /* As the memory fills: first without the source at hand, then a shorter piece. */
    auto room = [&] { return budget(~0u, kWorkReserve + kToneWork); };
    if ((lead + end - start) * frame + (end - start) * made <= room() + near_.frames * frame) holdNear(start - lead, end);
    else dropNear();
    end = std::min(end, start + std::max(room() / made, rate / 4));
    uint32_t bytes = 0;
    void* wav = renderToneToMemory(*sampleFile_, start, end, lead, tone.rendered(), near_, {toneAlloc, psramFree},
                                   toneStep, this, bytes, &why);
    trying_ = false;
    bool ok = wav && addMemoryFile(path.c_str(), wav, bytes, psramFree);
    if (wav && !ok) psramFree(wav);
    if (ok && !(ok = file && openWav(path, *file, &why))) dropMemoryFile(path.c_str());
    if (ok) {
        trial_.file = std::move(file);
        trial_.slice = i;
        trial_.seq = seq;
    }
    crosspad::KitPad kp;
    if (before >= 0 && (before != i || beforeIn != seq) && composeSlice(beforeIn, (uint8_t)before, kp)) setPad(beforeIn, kSample, (uint8_t)before, kp);
    if (composeSlice(seq, i, kp)) setPad(seq, kSample, i, kp);
    sweep();
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    const bool moot = pending_ & kEndsTrial;
    if (ok) {
        view_.trial.slice = i;
        view_.trial.seq = seq;
        view_.trial.tone = tone.rendered();
        ++view_.trial.rev;
        touch();
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    if (!ok && !moot) done("FX: " + why);
}

void Worker::doEndTrial() {
    dropNear();
    if (trial_.slice < 0) return;
    const uint8_t i = (uint8_t)trial_.slice;
    dropTrial();
    crosspad::KitPad kp;
    if (composeSlice(trial_.seq, i, kp)) setPad(trial_.seq, kSample, i, kp);
    sweep();
}

/// A beat's sample from its folder, with its cuts, and what each sequence makes of it.
void Worker::doReloadSample(const std::string& folder, const BeatMeta& meta) {
    if (!doLoadSample(beatFile(folder + "/sample.wav"), &meta.slices, meta.chopMode)) return;
    bool changed = false, own = false;
    for (uint8_t s = 0; s < kSeqs; ++s) {
        if (!looks_[s]) continue;
        const SeqSound& snd = meta.sound[s];
        const Tone made = snd.tone.rendered();
        bool twin = !made.any() || meta.spaceIn;
        for (int o = 0; o < s; ++o) twin = twin || (looks_[o] && looks_[o]->toned && looks_[o]->toned->made == made);
        for (const std::string& name : {tonedFile(folder, made), folder + "/sample_fx.wav"}) {      // the second: a beat of before 0.9.9
            if (twin) break;
            const std::string wav = beatFile(name);
            auto t = std::make_shared<Toned>(*this);
            if (!openWav(wav, t->file) || t->file.frames != sampleFile_->frames) continue;
            if (name == folder + "/sample_fx.wav" && !(made == meta.sound[0].tone.rendered())) continue;
            src_.forget(wav);
            t->made = made;
            t->len = sampleFile_->frames;
            t->saved = wav;
            Peaks peaks;
            const bool read = readPeaks(t->file, peaks, 256);
            useTone(s, t, snd.tone);
            if (read) showWave(s, peaks);
            twin = true;
        }
        std::string why;
        if (!doTone(s, snd.tone, why)) std::printf("[BeatFlow] FX of %c: %s\n", 'A' + s, why.c_str());   // shared, or not on the card: made again
        for (int i = 0; i < view_.slices.count; ++i) {
            looks_[s]->sliceEdits[i] = snd.slice[i];
            if (snd.sliceTones.has(i)) looks_[s]->sliceTones.set(i, snd.sliceTones.tone[i], snd.tone);
            changed = changed || snd.slice[i].any();
        }
        changed = changed || snd.tone.any();
        own = own || looks_[s]->sliceTones.own;
    }
    if (!changed && !own) return;
    if (own) setBusy("FX on the slices");    // made again: a beat's folder has the sample's alone
    publishSlices();
    showTones();
    done("");
}

void Worker::doClearSample() {
    dropSample();
    sampleFrom_.clear();
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.hasSample = false;
    view_.slices = Slices{};
    view_.sampleFrames = 0;
    view_.sampleSeconds = 0;
    view_.sampleName.clear();
    for (auto& l : view_.look) std::memset(l.wave, 0, sizeof l.wave);
    touch();
    xSemaphoreGive((SemaphoreHandle_t)lock_);
}

// ── beats ────────────────────────────────────────────────────────────────

void Worker::doSave(const BeatMeta& in, bool quiet) {
    if (!quiet) setBusy("saving");
    auto over = [this](bool ok) {
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.saveOk = ok;
        ++view_.saveRev;
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    };
    std::unique_ptr<BeatData> beat(new (std::nothrow) BeatData());
    if (!beat) {
        done("not enough memory, not saved");
        over(false);
        return;
    }
    player_->engine().readBeat(*beat);
    BeatMeta meta = in;
    meta.kit = kitPath_;
    meta.bass = notePath_[0];
    meta.pitch = notePath_[1];
    meta.hasSample = sampleFile_ != nullptr;
    meta.sampleFrom = view_.sampleName;
    meta.chopMode = view_.chopMode;
    meta.slices = view_.slices;
    for (uint8_t s = 0; s < kSeqs; ++s) {
        meta.sound[s].tone = look(s).tone;
        meta.sound[s].sliceTones = look(s).sliceTones;
    }
    meta.ownPads = view_.ownPads;
    for (int p = 0; p < kPads; ++p) meta.padName[p] = view_.padName[p];
    const std::string root = beatsRoot();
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
    if (ok && meta.hasSample && sampleFrom_ != wav) ok = copyWav(*sampleFile_, 0, 0, 1.0f, sampleFile_->rate, (wav + ".part").c_str());
    /* Named by what they are made with, so one that plays is never written over. */
    auto eachToned = [&](auto&& job) {
        for (const auto& l : looks_)
            if (ok && l && l->toned) job(*l->toned, tonedFile(folder, l->toned->made));
    };
    std::vector<std::string> staged;
    eachToned([&](Toned& t, const std::string& name) {
        if (t.saved == name || std::find(staged.begin(), staged.end(), name) != staged.end()) return;
        ok = copyWav(t.file, 0, 0, 1.0f, t.file.rate, (name + ".part").c_str());
        staged.push_back(name);
    });
    if (ok && (meta.ownPads || meta.hasSample)) forgetFiles(folder);
    for (int p = 0; ok && p < kPads; ++p) {
        if (!(meta.ownPads & (1u << p))) continue;
        const std::string path = padFile(folder, p);
        if (padFrom_[p] == path) continue;
        if (!own_[p]) {          // emptied: no file says so
            fs.remove(path.c_str());
            padFrom_[p] = path;
            continue;
        }
        const OwnPad& s = *own_[p];
        ok = copyWav(s.file, s.start, s.end, s.gain, s.file.rate, (path + ".part").c_str()) && swapIn(path);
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
        for (const std::string& name : staged) ok = swapIn(name) && ok;
        std::vector<std::string> keep;
        eachToned([&](Toned& t, const std::string& name) {
            t.saved = name;
            keep.push_back(name);
            keep.push_back(t.file.path);
        });
        std::vector<std::string> old;
        fs.forEach(folder, [&](const char* name, bool isDir) {
            const std::string path = folder + "/" + name;
            if (!isDir && !std::strncmp(name, "sample_fx", 9) && std::find(keep.begin(), keep.end(), path) == keep.end()) old.push_back(path);
            return true;
        });
        for (const std::string& path : old)
            if (ok) fs.remove(path.c_str());
        src_.forget(folder);
    }
    if (ok) {
        writeText(root + "/.last", beatFolderName(meta.name));
        /* Opened from what a save cut short had left, and that is replaced now. */
        bool left = sampleFile_ && sampleFile_->path == wav + ".bak";
        eachToned([&](Toned& t, const std::string& name) { left = left || t.file.path == name + ".bak"; });
        if (left) doReloadSample(folder, meta);
        for (int p = 0; p < kPads; ++p)
            if (own_[p] && own_[p]->file.path == padFile(folder, p) + ".bak") doLoadPad(PadJob{(uint8_t)p, padFile(folder, p), false, false}, meta.padName[p], true);
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    if (ok) {
        view_.folder = folder;
        /* Into the list by itself: a scan reads every kit on the card. */
        const std::string name = beatFolderName(meta.name);
        const auto at = std::lower_bound(view_.beats.begin(), view_.beats.end(), name,
                                         [](const ListEntry& e, const std::string& n) { return e.name < n; });
        if (at == view_.beats.end() || at->name != name) {
            SharedList::List more(view_.beats.begin(), at);
            more.push_back(ListEntry{folder, name});
            more.insert(more.end(), at, view_.beats.end());
            view_.beats.set(std::move(more));
            ++view_.listsRev;
        }
    }
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    if (!ok) done("could not save, check the card");
    else if (!quiet) done("saved " + beatFolderName(meta.name));
    over(ok);
}

void Worker::doOpen(const std::string& folder) {
    setBusy("opening the beat");
    std::string text, why;
    std::shared_ptr<BeatData> opened(new (std::nothrow) BeatData());
    BeatMeta meta;
    if (!opened || !readText(beatFile(folder + "/beat.json"), text)) { done("cannot open the beat"); return; }
    if (!parseBeatJson(text, *opened, meta, &why)) { done(why); return; }
    if (std::FILE* f = std::fopen(beatFile(folder + "/seq.bin").c_str(), "rb")) {
        if (!readSeqBin(f, *opened)) std::printf("[BeatFlow] %s/seq.bin: unreadable, events left out\n", folder.c_str());
        std::fclose(f);
    }
    auto find = [](const SharedList& list, const std::string& path) {
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].path == path) return (int)i;
        return -1;
    };
    const int kit = find(view_.kits, meta.kit);
    const int bass = noteFile(kBass, meta.bass);
    dropLooks();
    const Look& was = *looks_[0];
    const bool edited = std::any_of(was.edits, was.edits + kPads, [](const PadEdit& e) { return e.any(); });
    if (kit >= 0 && (kit != view_.kit || view_.ownPads || edited)) doLoadKit(kit);
    for (int p = 0; p < kPads; ++p)
        if (meta.ownPads & (1u << p)) {
            const std::string file = beatFile(padFile(folder, p));
            doLoadPad(PadJob{(uint8_t)p, crosspad::getFileSystem().exists(file.c_str()) ? file : std::string(), false, false}, meta.padName[p]);
        }
    for (uint8_t s = 0; s < kSeqs; ++s) {
        if (!opened->seqs[s].used || !addLook(s, 0)) continue;
        for (uint8_t p = 0; p < kPads; ++p)
            if (kit >= 0 || own_[p]) looks_[s]->edits[p] = meta.sound[s].edit[p];   // on another kit's pads they would mean nothing
    }
    for (uint8_t s = 0; s < kSeqs; ++s)
        for (uint8_t p = 0; looks_[s] && p < kPads; ++p) looks_[s]->stale |= (uint16_t)((looks_[s]->edits[p].any() ? 1u : 0u) << p);
    for (uint8_t s = 0; s < kSeqs; ++s)
        for (uint8_t p = 0; looks_[s] && p < kPads; ++p)
            if (looks_[s]->edits[p].any()) rebuildPad(s, p);
    const int pitch = noteFile(kPitch, meta.pitch);
    if (bass >= 0 && bass != view_.bass) doLoadInstrument(kBass, bass);
    if (pitch >= 0 && pitch != view_.pitch) doLoadInstrument(kPitch, pitch);
    /* What the card no longer has gets a sound all the same, and is said. */
    const bool missing = kit < 0 || bass < 0 || (pitch < 0 && !meta.pitch.empty());
    if (view_.kit < 0) doLoadKit(0);
    if (view_.bass < 0) doLoadInstrument(kBass, 0);
    if (view_.pitch < 0) doLoadInstrument(kPitch, 0);
    if (meta.hasSample) doReloadSample(folder, meta);
    else doClearSample();
    if (view_.hasSample && !meta.sampleFrom.empty()) {   // its own name, not sample.wav's (0.1 wrote a path)
        xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
        view_.sampleName = meta.sampleFrom.find('/') == std::string::npos ? meta.sampleFrom : baseName(meta.sampleFrom);
        touch();
        xSemaphoreGive((SemaphoreHandle_t)lock_);
    }
    const size_t slash = folder.rfind('/');
    const std::string root = beatsRoot();
    writeText(root + "/.last", folder.substr(slash + 1));
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.opened = std::move(opened);
    view_.openedMeta = std::make_shared<const BeatMeta>(meta);
    view_.folder = folder;
    ++view_.openedRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    done("opened " + meta.name + (missing ? " (some sounds are not on the card)" : ""));
}

/// Every sequence's mix, for a render of its own.
void Worker::fillLooks(ExportJob& job, const BeatMeta& meta) {
    for (uint8_t s = 0; s < kSeqs; ++s) {
        std::memcpy(job.look[s].eq, meta.sound[s].eq, sizeof job.look[s].eq);
        std::copy_n(meta.sound[s].pads, kPads, job.look[s].pads);
        sendsOf(s, job.look[s].space);
    }
}

void Worker::doExport(const BeatMeta& meta, uint8_t seq) {
    setBusy("exporting");
    std::unique_ptr<BeatData> beat(new (std::nothrow) BeatData());
    if (!beat) { done("not enough memory to export"); return; }
    player_->engine().readBeat(*beat);
    ExportJob job;
    job.beat = beat.get();
    for (uint8_t t = 0; t < kTracks; ++t) job.sounds[t] = &sounds_[t];
    fillLooks(job, meta);
    job.pool = &s_pool;
    job.growPool = growPool;
    job.master = meta.master;
    for (uint8_t t = 0; t < kTracks; ++t) job.level[t] = player_->engine().audible(t) ? (float)meta.level[t] / 100.0f : 0.0f;
    job.rate = player_->rate();
    job.seq = seq;
    const std::string root = beatsRoot();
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
    trimPool();
    done(ok ? "exported " + baseName(path) + ".wav" : "export: " + why);
}

void Worker::doFreeze(const BeatMeta& meta, uint8_t track, uint8_t seq) {
    setBusy("freezing");
    std::unique_ptr<BeatData> beat(new (std::nothrow) BeatData());
    auto* fz = new (std::nothrow) FrozenAudio();
    if (!beat || !fz) {
        delete fz;
        done("not enough memory to freeze");
        return;
    }
    player_->engine().readBeat(*beat);
    ExportJob job;
    job.beat = beat.get();
    for (uint8_t t = 0; t < kTracks; ++t) job.sounds[t] = &sounds_[t];
    fillLooks(job, meta);
    job.pool = &s_pool;
    job.growPool = growPool;
    job.master.on = false;
    job.rate = player_->rate();
    job.seq = seq;
    std::string why;
    const bool rendered = renderFreeze(job, track, *fz, kFreezeMem, &why);
    trimPool();
    if (!rendered) {
        delete fz;
        done("freeze: " + why);
        return;
    }
    xSemaphoreTake((SemaphoreHandle_t)lock_, portMAX_DELAY);
    view_.frozen = fz;
    ++view_.frozenRev;
    xSemaphoreGive((SemaphoreHandle_t)lock_);
    static constexpr const char* kNames[kTracks] = {"drums", "slicer", "808", "pitch"};
    char msg[64];
    std::snprintf(msg, sizeof msg, "frozen %s %c (%u kB)", kNames[track],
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
