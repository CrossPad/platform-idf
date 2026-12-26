// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/StudioKit.hpp"

#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/platform/IFileSystem.hpp>
#include <crosspad/platform/PlatformServices.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace beatflow {

using crosspad::HeadPlan;
using crosspad::KitPad;
using crosspad::SampleDesc;
using crosspad::SampleStore;

// ── the card ─────────────────────────────────────────────────────────────

/* Copied out: the streaming task reads by it while the loader opens others. */
bool CardSource::find(const char* path, WavFile& f) {
    {
        std::lock_guard<std::mutex> hold(lock_);
        for (const WavFile& e : seen_)
            if (e.dataAt && !std::strcmp(e.path, path)) { f = e; return true; }
    }
    if (!openWav(path, f)) return false;
    std::lock_guard<std::mutex> hold(lock_);
    for (WavFile& e : seen_)
        if (!e.dataAt || !std::strcmp(e.path, path)) { e = f; return true; }
    if (seen_.size() < kMost) {
        seen_.push_back(f);
    } else {
        seen_[oldest_] = f;
        oldest_ = (oldest_ + 1) % kMost;
    }
    return true;
}

bool CardSource::describe(const char* path, SampleDesc& out) {
    WavFile f;
    if (!find(path, f)) return false;
    out.frames = f.frames;
    out.sampleRate = f.rate;
    out.channels = f.channels;
    out.bits = f.bits;
    std::lock_guard<std::mutex> hold(lock_);
    if (rate_ && ratePath_ == path) out.sampleRate = rate_;
    return true;
}

uint32_t CardSource::read(const char* path, uint32_t first, uint32_t frames, int16_t* dst) {
    WavFile f;
    return find(path, f) ? readFrames(f, read_, first, frames, dst) : 0;
}

void CardSource::setRate(const char* path, uint32_t rate) {
    std::lock_guard<std::mutex> hold(lock_);
    ratePath_ = path;
    rate_ = rate;
}

void CardSource::forget(const std::string& dir) {
    std::lock_guard<std::mutex> hold(lock_);
    for (WavFile& e : seen_)
        if (!std::strncmp(e.path, dir.c_str(), dir.size())) e.dataAt = 0;
}

// ── a kit's pads ─────────────────────────────────────────────────────────

namespace {

/// What the interpolation reads past the last frame it plays.
constexpr uint32_t kPast = 8;
/// A head is never cut shorter than this for a trim: moved later, the trim's
/// end streams, and the card is given this long to begin.
constexpr uint32_t kLeastFrames = 8192;

/// The file a layer plays: its own, or the copy rendered for its pad's filters and reverse.
struct LayerFile {
    std::string path;
    uint32_t start = 0, end = 0;
    bool pitchInFile = false;
};

LayerFile layerFile(CardSource& src, const char* kitPath, const crosspad::TakePad& pad, const crosspad::TakeLayer& layer) {
    LayerFile f;
    const std::string logical = crosspad::takeLayerLogical(kitPath, layer);
    f.path = crosspad::kitFsPath(logical);
    f.start = layer.start;
    f.end = layer.end;
    const std::string copyLogical = crosspad::takeLayerCopy(pad, logical);
    if (copyLogical.empty()) return f;
    const std::string copy = crosspad::kitFsPath(copyLogical);
    if (!crosspad::getFileSystem().exists(copy.c_str())) return f;   // unfiltered beats silent
    if (pad.reverse) {      // the copy runs backwards: the trim's end is where it starts
        SampleDesc d;
        if (!src.describe(f.path.c_str(), d) || !d.frames) return f;
        const uint32_t e = f.end && f.end < d.frames ? f.end : d.frames, b = std::min(f.start, e);
        f.start = d.frames - e;
        f.end = b ? d.frames - b : 0;
    }
    f.path = copy;
    f.pitchInFile = true;
    return f;
}

/// Frames a head of @p start..@p end can use.
uint32_t useful(const SampleDesc& d, uint32_t start, uint32_t end) {
    const uint32_t from = SampleStore::trimStart(start, end, d.frames);
    const uint32_t to = end && end < d.frames ? std::min(d.frames, std::max(end + kPast, from + kLeastFrames)) : d.frames;
    return to > from ? to - from : 0;
}

/// A head of at most @p headBytes, halved while there is no memory for it.
uint16_t loadHead(SampleStore& store, const SampleDesc& d, const char* path, uint32_t start, uint32_t end, uint32_t headBytes) {
    const uint32_t frameBytes = d.channels * 2u, least = HeadPlan{}.headBytesMin / frameBytes;
    uint32_t frames = std::min(headBytes / frameBytes, useful(d, start, end));
    uint16_t slot = store.load(path, frames, start, end);
    while (slot == SampleStore::kNoSlot && frames / 2 >= least) {
        frames /= 2;
        slot = store.load(path, frames, start, end);
    }
    return slot;
}

} // namespace

uint32_t planHeads(CardSource& src, const crosspad::TakeSpec& spec, uint32_t budget) {
    uint32_t bytes[crosspad::TakeSpec::kMaxLayers];
    uint16_t n = 0;
    for (const crosspad::TakePad& tp : spec.pads)
        for (uint8_t i = 0; i < tp.layerCount && n < crosspad::TakeSpec::kMaxLayers; ++i) {
            const LayerFile lf = layerFile(src, spec.kitPath, tp, spec.layers[tp.firstLayer + i]);
            SampleDesc d;
            if (src.describe(lf.path.c_str(), d)) bytes[n++] = useful(d, lf.start, lf.end) * d.channels * 2u;
        }
    HeadPlan plan;
    plan.budgetBytes = budget;
    return plan.resolve(bytes, n);
}

uint16_t buildPad(SampleStore& store, CardSource& src, const crosspad::TakeSpec& spec, uint8_t p, uint32_t headBytes, KitPad& kp) {
    const crosspad::TakePad& tp = spec.pads[p];
    kp = KitPad{};
    kp.choke = (uint8_t)(tp.choke & 0x07);
    kp.gain = crosspad::SamplerKit::volumeToGain(tp.volume);
    kp.pan = crosspad::SamplerKit::panToBalance(tp.pan + 64);
    kp.semitones = tp.pitch;
    kp.roundRobin = tp.cycle;
    if (tp.attack) kp.attackMs = (float)tp.attack;
    if (tp.synth) {
        kp.synth = true;
        kp.drum = tp.drum;
        return 1;
    }
    for (uint8_t i = 0; i < tp.layerCount && kp.layerCount < KitPad::kMaxLayers; ++i) {
        const LayerFile lf = layerFile(src, spec.kitPath, tp, spec.layers[tp.firstLayer + i]);
        SampleDesc d;
        if (!src.describe(lf.path.c_str(), d)) {
            std::printf("[BeatFlow] pad %d: cannot read %s\n", p + 1, lf.path.c_str());
            continue;
        }
        const uint16_t slot = loadHead(store, d, lf.path.c_str(), lf.start, lf.end, headBytes);
        if (slot == SampleStore::kNoSlot) {
            std::printf("[BeatFlow] pad %d: no memory for %s\n", p + 1, lf.path.c_str());
            continue;
        }
        kp.layers[kp.layerCount++] = {slot, lf.start, lf.end};
        if (lf.pitchInFile) kp.semitones = 0;    // the copy has it already
    }
    return kp.layerCount;
}

bool filePad(SampleStore& store, CardSource& src, const char* path, uint32_t start, uint32_t end, uint32_t headBytes, KitPad& kp) {
    kp = KitPad{};
    SampleDesc d;
    if (!src.describe(path, d)) return false;
    const uint16_t slot = loadHead(store, d, path, start, end, headBytes);
    if (slot == SampleStore::kNoSlot) return false;
    kp.layers[0] = {slot, start, end};
    kp.layerCount = 1;
    return true;
}

int slicePads(SampleStore& store, CardSource& src, const char* path, const Slices& s, uint32_t budget, KitPad out[kPads]) {
    for (int i = 0; i < kPads; ++i) out[i] = KitPad{};
    SampleDesc d;
    if (!src.describe(path, d)) return 0;
    uint32_t bytes[Slices::kMax];
    for (int i = 0; i < s.count; ++i) bytes[i] = useful(d, s.start[i], s.endOf(i)) * d.channels * 2u;
    HeadPlan plan;
    plan.budgetBytes = budget;
    const uint32_t head = plan.resolve(bytes, s.count);
    int n = 0;
    for (int i = 0; i < s.count; ++i) {
        if (!filePad(store, src, path, s.start[i], s.endOf(i), head, out[i])) continue;
        out[i].choke = 1;       // one slice at a time, as a Slice kit's are
        ++n;
    }
    return n;
}

} // namespace beatflow
