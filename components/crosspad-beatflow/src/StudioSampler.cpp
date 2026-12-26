// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/StudioSampler.hpp"
#include "beatflow/BeatEngine.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#if defined(ESP_PLATFORM)
  #include <esp_heap_caps.h>
#endif

namespace beatflow {

using crosspad::KitPad;
using crosspad::PitchedInstrument;
using crosspad::SamplerEngineBase;

namespace {

/* The voices are read and written every block, and claimed by compare-and-swap:
 * internal RAM, where there is some. An export has time and takes PSRAM. */
template <class T>
T* make(bool internal) {
#if defined(ESP_PLATFORM)
    void* p = internal ? heap_caps_aligned_alloc(16, sizeof(T), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : nullptr;
    if (!p) p = heap_caps_aligned_alloc(16, sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? new (p) T() : nullptr;
#else
    (void)internal;
    return new (std::nothrow) T();
#endif
}
template <class T>
void drop(T*& p) {
    if (!p) return;
#if defined(ESP_PLATFORM)
    p->~T();
    heap_caps_free(p);
#else
    delete p;
#endif
    p = nullptr;
}

constexpr int noteIndex(uint8_t track) { return track == kBass ? 0 : 1; }
constexpr uint8_t kNoPad = 0xFF;
constexpr uint32_t kGateSpins = 200;

} // namespace

StudioSampler::StudioSampler(bool live)
    : drums_(make<Drums>(live)), slices_(make<SliceE>(live)),
      notes_{make<PitchedInstrument>(live), make<PitchedInstrument>(live)} {
    for (auto& seq : level_)
        for (auto& l : seq) l.store(100, std::memory_order_relaxed);
    own_[0] = make<Look>(false);
    for (auto& of : of_) of.store(own_[0], std::memory_order_relaxed);
    for (auto* n : notes_)
        if (n) n->setVoiceCap(kNoteVoices);
    for (uint8_t t : {kDrums, kSample}) {
        if (!engine(t)) continue;
        setVoices(t, 0);
        if (own_[0]) engine(t)->setKit(&own_[0]->kit[t]);
    }
    setOutputRate(outRate_);
}

StudioSampler::~StudioSampler() {
    closeStreams();
    drop(drums_);
    drop(slices_);
    for (auto*& n : notes_) drop(n);
    for (auto*& l : own_) drop(l);
}

StudioSampler::Look::Look() {
    for (auto& g : gain) g.store(1.0f, std::memory_order_relaxed);
    for (auto& p : pan) p.store(0.0f, std::memory_order_relaxed);
}

// ── the loader ───────────────────────────────────────────────────────────

void StudioSampler::setCard(crosspad::BlockPool* pool, void (*grow)(uint32_t)) {
    pool_ = pool;
    grow_ = grow;
    for (uint8_t t : {kDrums, kSample})
        if (engine(t)) engine(t)->bind(pool_, store_[t]);
}

void StudioSampler::setStore(uint8_t track, crosspad::SampleStore* store) {
    if (!engine(track)) return;
    store_[track] = store;
    engine(track)->bind(pool_, store);
    if (track == kSample) slices_->setPreviewSource(store ? store->source() : nullptr);
}

void StudioSampler::setVoices(uint8_t track, uint8_t cap) {
    if (!engine(track)) return;
    const uint8_t most = track == kDrums ? kDrumVoices : kSliceVoices;
    SamplerEngineBase::Params p;
    p.maxVoices = cap ? std::min(cap, most) : most;
    p.streamBlocks = kRingBlocks;
    engine(track)->setParams(p);
}

float StudioSampler::mixedGain(const Look& l, uint8_t p, uint8_t seq) const {
    return l.gain[p].load(std::memory_order_relaxed) * (float)level_[seq][p].load(std::memory_order_relaxed) * 0.01f;
}

float StudioSampler::mixedPan(const Look& l, uint8_t p, uint8_t seq) const {
    return std::clamp(l.pan[p].load(std::memory_order_relaxed) + (float)pan_[seq][p].load(std::memory_order_relaxed) * 0.02f, -1.0f, 1.0f);
}

bool StudioSampler::setPad(uint8_t track, uint8_t pad, const KitPad& next, uint8_t seq) {
    if (!engine(track) || pad >= kPads || !own(seq)) return false;
    Look& l = *own_[seq];
    KitPad kp = next;
    if (track == kDrums) {
        l.gain[pad].store(next.gain, std::memory_order_relaxed);
        l.pan[pad].store(next.pan, std::memory_order_relaxed);
        kp.gain = mixedGain(l, pad, seq);
        kp.pan = mixedPan(l, pad, seq);
    }
    engine(track)->replacePad(l.kit[track], pad, kp, aTick);
    return true;
}

bool StudioSampler::own(uint8_t seq) {
    if (seq >= kSeqs) return false;
    const Look* as = look(seq);
    if (as && as == own_[seq]) return true;
    if (!own_[seq] && !(own_[seq] = make<Look>(false))) return false;
    if (!as) return false;
    /* Nobody plays it yet, or not since a moment: the pads are replaced as under a note. */
    Look& l = *own_[seq];
    for (uint8_t p = 0; p < kPads; ++p) {
        l.gain[p].store(as->gain[p].load(std::memory_order_relaxed), std::memory_order_relaxed);
        l.pan[p].store(as->pan[p].load(std::memory_order_relaxed), std::memory_order_relaxed);
        for (uint8_t t : {kDrums, kSample})
            if (engine(t)) engine(t)->replacePad(l.kit[t], p, as->kit[t].pad[p], aTick);
    }
    l.hasWhole.store(false, std::memory_order_seq_cst);
    std::memcpy(l.whole, as->whole, sizeof l.whole);
    l.wholeRate = as->wholeRate;
    l.wholeFrames = as->wholeFrames;
    l.hasWhole.store(as->hasWhole.load(std::memory_order_acquire), std::memory_order_release);
    of_[seq].store(&l, std::memory_order_release);
    return true;
}

void StudioSampler::disown(uint8_t seq) {
    if (!seq || seq >= kSeqs) return;
    follow(seq, 0);
    if (!own_[seq]) return;
    for (uint8_t t : {kDrums, kSample})
        for (uint8_t p = 0; engine(t) && p < kPads; ++p) engine(t)->replacePad(own_[seq]->kit[t], p, KitPad{}, aTick);
}

void StudioSampler::follow(uint8_t seq, uint8_t as) {
    if (seq < kSeqs && as < kSeqs) of_[seq].store(look(as), std::memory_order_release);
}

bool StudioSampler::setBank(uint8_t track, crosspad::SampleBank* bank, const crosspad::InstrumentParams& p) {
    if (!isMelodic(track) || !notes_[noteIndex(track)]) return true;
    bool safe = false;
    notes_[noteIndex(track)]->installBank(bank, p, nullptr, kGateSpins, aTick, &safe);
    return safe;
}

void StudioSampler::load(uint8_t track, const TrackSounds& s) {
    if (isMelodic(track)) {
        setBank(track, s.bank, s.notes);
        return;
    }
    if (!s.store) return;
    setStore(track, s.store);
    setVoices(track, s.voices);
    if (!s.pads) {
        for (uint8_t p = 0; p < kPads; ++p) setPad(track, p, s.pad[p]);
        return;
    }
    for (uint8_t q = 0; q < kSeqs; ++q) {
        if (q && s.pads->look(q) == s.pads->look(0)) continue;
        for (uint8_t p = 0; p < kPads; ++p) setPad(track, p, s.pads->padNow(track, p, q), q);
    }
}

void StudioSampler::setWhole(const char* path, uint32_t rate, uint32_t frames, uint8_t seq) {
    if (!own(seq)) return;
    Look& l = *own_[seq];
    if (l.hasWhole.load(std::memory_order_acquire) && path && !std::strcmp(l.whole, path) && l.wholeRate == rate && l.wholeFrames == frames) return;
    l.hasWhole.store(false, std::memory_order_seq_cst);
    aTick();        // a block that began with the old name is over
    aTick();
    if (!path || std::strlen(path) >= sizeof l.whole) return;
    std::snprintf(l.whole, sizeof l.whole, "%s", path);
    l.wholeRate = rate;
    l.wholeFrames = frames;
    l.hasWhole.store(true, std::memory_order_release);
}

bool StudioSampler::sweep(uint8_t track) {
    SamplerEngineBase* e = engine(track);
    if (!e || !store_[track]) return true;
    bool clean = true;
    for (uint16_t i = 0; i < crosspad::SampleStore::kMaxSlots; ++i) {
        if (!store_[track]->slot(i)) continue;
        bool named = false;
        for (const Look* o : own_)
            for (uint8_t p = 0; o && p < kPads && !named; ++p) {
                const KitPad& kp = o->kit[track].pad[p];
                for (uint8_t l = 0; l < kp.layerCount; ++l) named |= kp.layers[l].slot == i;
            }
        if (named) continue;
        if (e->slotInUse(i)) clean = false;
        else store_[track]->unloadSlot(i);
    }
    return clean;
}

void StudioSampler::hush(uint8_t track) {
    if (!engine(track)) return;
    engine(track)->allNotesOff();
    if (track == kSample) slices_->previewStop();
}

void StudioSampler::setPadMix(uint8_t pad, const PadMix& m, uint8_t seq) {
    if (pad >= kPads || seq >= kSeqs) return;
    const uint8_t level = std::min(m.level, kPadLevelMax);
    const bool moved = level_[seq][pad].exchange(level, std::memory_order_relaxed) != level;
    const bool turned = pan_[seq][pad].exchange(m.pan, std::memory_order_relaxed) != m.pan;
    semis_[seq][pad].store(m.semis, std::memory_order_relaxed);
    /* Heard on what sounds, as Studio's Pad Mixer is; the next hit reads it from the pad (play()). */
    if ((moved || turned) && ok() && playing_.load(std::memory_order_relaxed) == seq)
        drums_->setPadMixGains(pad, mixedGain(*look(seq), pad, seq), mixedPan(*look(seq), pad, seq));
}

void StudioSampler::setOverloaded(bool on) {
    if (!ok()) return;
    drums_->setOverloaded(on);
    slices_->setOverloaded(on);
    for (auto* n : notes_) n->setOverloaded(on);
}

KitPad StudioSampler::padNow(uint8_t track, uint8_t pad, uint8_t seq) const {
    const Look* l = look(seq);
    if (!l || track >= 2 || pad >= kPads) return KitPad{};
    KitPad kp = l->kit[track].pad[pad];
    if (track == kDrums) {
        kp.gain = l->gain[pad].load(std::memory_order_relaxed);
        kp.pan = l->pan[pad].load(std::memory_order_relaxed);
    }
    return kp;
}

// ── the card ─────────────────────────────────────────────────────────────

void StudioSampler::serviceStreams() {
    if (!pool_) return;
    uint32_t waiting = 0;
    for (uint8_t t : {kDrums, kSample}) {
        if (!engine(t) || !store_[t]) continue;
        engine(t)->serviceIo();
        waiting += engine(t)->ringsWaiting();
    }
    /* They ask again while their heads play: time enough to find them a page. */
    if (waiting && grow_) grow_(waiting * kRingBlocks);
}

void StudioSampler::serviceAhead(uint32_t frames) {
    if (!pool_) return;
    /* An octave up a voice reads two frames of its file for one it plays, and
     * a 48 kHz file a little more: eight covers every step a pad can be set to. */
    const uint32_t want = std::min<uint32_t>(frames * 8, 8192);
    for (int i = 0; i < 64; ++i) {
        serviceStreams();
        uint32_t lead = UINT32_MAX;
        for (uint8_t t : {kDrums, kSample})
            if (engine(t) && store_[t]) lead = std::min(lead, engine(t)->streamLead());
        if (lead >= want) return;
    }
}

void StudioSampler::closeStreams() {
    for (uint8_t t : {kDrums, kSample}) {
        SamplerEngineBase* e = engine(t);
        if (!e || !pool_) continue;
        e->beginMutation();
        for (int i = 0; i < 500 && !e->abandonVoices(); ++i) aTick();
        for (int i = 0; i < 500 && e->previewBusy() && !e->previewAbandon(); ++i) aTick();
        e->endMutation();
    }
    queued_ = 0;
}

uint32_t StudioSampler::starved() const {
    uint32_t n = 0;
    for (uint8_t t : {kDrums, kSample}) {
        if (!engine(t)) continue;
        const auto c = engine(t)->counters();
        n += c.underruns + c.streamRefused;
    }
    return n;
}

// ── the render ───────────────────────────────────────────────────────────

void StudioSampler::setOutputRate(uint32_t rate) {
    outRate_ = rate ? rate : 44100;
    for (uint8_t t : {kDrums, kSample})
        if (engine(t)) engine(t)->onPrepare(kMaxBlock, outRate_);
    for (auto* n : notes_)
        if (n) n->onPrepare(kMaxBlock, outRate_);
}

/* In order of their frames, those of one frame as they came. */
void StudioSampler::queue(const Queued& q) {
    if (q.track >= kTracks || !ok()) return;
    if (queued_ >= kMaxQueued) {
        play(q);        // a frame early rather than lost: a release that never came would hang its note
        return;
    }
    int at = queued_++;
    for (; at > 0 && q_[at - 1].offset > q.offset; --at) q_[at] = q_[at - 1];
    q_[at] = q;
}

void StudioSampler::trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset, uint8_t seq) {
    if (vel) queue(Queued{offset, track, id, vel, seq < kSeqs ? seq : (uint8_t)0});
}

void StudioSampler::release(uint8_t track, uint8_t id, uint32_t offset) {
    if (isMelodic(track)) queue(Queued{offset, track, id, 0, 0});
}

void StudioSampler::play(const Queued& q) {
    if (isMelodic(q.track)) {
        PitchedInstrument& n = *notes_[noteIndex(q.track)];
        if (q.vel) n.noteOn(q.id, q.vel, kNoPad);
        else n.noteOff(q.id);
        return;
    }
    Look& l = *look(q.seq);
    if (q.id == kWhole && q.track == kSample) {
        slices_->allNotesOff();
        if (!l.hasWhole.load(std::memory_order_acquire)) return;
        wholeStep_.store((float)l.wholeRate / (float)outRate_, std::memory_order_relaxed);
        slices_->previewStart(l.whole, 0, l.wholeFrames, (float)q.vel / 127.0f);
        return;
    }
    if (q.id >= kPads) return;
    if (engine(q.track)->kit() != &l.kit[q.track]) engine(q.track)->setKit(&l.kit[q.track]);
    if (q.track == kSample) {
        if (slices_->previewBusy()) slices_->previewStop();
        slices_->noteOn(q.id, q.vel);
        return;
    }
    playing_.store(q.seq, std::memory_order_relaxed);
    KitPad& kp = l.kit[kDrums].pad[q.id];
    kp.gain = mixedGain(l, q.id, q.seq);
    kp.pan = mixedPan(l, q.id, q.seq);
    drums_->noteOn(q.id, q.vel, semis_[q.seq][q.id].load(std::memory_order_relaxed));
}

/* A piece from its own first frame on, so the engines' kernels get the
 * alignment they are fast with wherever in the block a hit falls. */
void StudioSampler::mixPiece(uint8_t track, float* out, uint32_t frames, float gain) {
    std::fill(piece_, piece_ + frames * 2, 0.0f);
    bool silent;
    if (isMelodic(track)) {
        PitchedInstrument& n = *notes_[noteIndex(track)];
        n.mix(piece_, frames);
        silent = n.lastMixSilent();
    } else {
        SamplerEngineBase& e = *engine(track);
        e.mix(piece_, frames);
        silent = e.lastMixSilent();
        if (track == kSample) {
            constexpr uint8_t kPlaying = 2;     // previewState()
            if (e.previewState() == kPlaying) {
                e.mixPreview(piece_, frames);
                silent = false;
            }
            if (e.previewState() == kPlaying) {
                wholePos_ += (double)frames * wholeStep_.load(std::memory_order_relaxed);
                wholeAt_.store((int32_t)wholePos_, std::memory_order_relaxed);
            } else {
                wholePos_ = 0;
                wholeAt_.store(-1, std::memory_order_relaxed);
            }
        }
    }
    if (silent || gain == 0.0f) return;
    for (uint32_t i = 0; i < frames * 2; ++i) out[i] += piece_[i] * gain;
}

void StudioSampler::render(float* out, uint32_t frames, const float gain[kTracks]) {
    for (uint8_t t = 0; t < kTracks; ++t) renderTrack(t, out, frames, gain[t]);
    endBlock();
}

void StudioSampler::renderTrack(uint8_t t, float* out, uint32_t frames, float gain) {
    if (!ok()) return;
    uint32_t at = 0;
    int next = 0;
    while (at < frames) {
        uint32_t end = std::min(frames, at + kMaxBlock);
        for (; next < queued_; ++next) {
            if (q_[next].track != t) continue;
            if (q_[next].offset > at) {
                end = std::min(end, q_[next].offset);
                break;
            }
            play(q_[next]);
        }
        mixPiece(t, out + 2 * (size_t)at, end - at, gain);
        at = end;
    }
    for (; next < queued_; ++next)          // past the block: its last frame
        if (q_[next].track == t) play(q_[next]);
}

uint8_t StudioSampler::active() const {
    if (!ok()) return 0;
    return (uint8_t)(drums_->voicesActive() + slices_->voicesActive() + notes_[0]->activeVoices() + notes_[1]->activeVoices() +
                     (wholeAt() >= 0 ? 1 : 0));
}

} // namespace beatflow
