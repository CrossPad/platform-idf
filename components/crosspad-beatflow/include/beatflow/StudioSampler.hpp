// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Every sound of a beat, played by CrossPad Studio's engines: the drums and
 * the slices each by a SamplerEngine (heads in RAM, the rest streamed from the
 * card, layers, choke groups, the pads' own pitch and attack, the drum
 * synthesizer), the 808 and PITCH each by a PitchedInstrument (zones, loops
 * with their crossfade, release). An engine a track, so no track takes
 * another's voices, with Studio's own limits: 12 drums, 4 slices, 4 notes.
 *
 * What is Beat Flow's is the clock: a hit is kept until the render reaches its
 * frame, and the block is rendered in pieces that begin on the hits -- so a
 * beat sounds the same live, frozen and exported.
 *
 * Sounds change while it plays as Studio's do: a pad at a time, what sounds
 * plays its old sample out, and a head is freed once nothing reads it.
 *
 * The drums' and the slices' pads are a sequence's: a hit says which one it is
 * of, so a chain changes sounds on the frame its next sequence begins, and what
 * rings of the one before rings on. A sequence takes memory once it is given a
 * pad; until then it sounds as the one it follows (the first, or its original). */

#include "beatflow/BeatTypes.hpp"

#include <crosspad/instrument/PitchedInstrument.hpp>
#include <crosspad/sampler/SamplerEngine.hpp>

#include <atomic>
#include <cstdint>

namespace beatflow {

/// What a track plays. The worker's: the live sampler and an export's are given it.
struct TrackSounds {
    // drums, slices
    crosspad::SampleStore* store = nullptr;
    crosspad::KitPad       pad[kPads];
    const class StudioSampler* pads = nullptr;   ///< the pads are this one's, every sequence's, in place of those
    uint8_t                voices = 0;      ///< the kit's own cap, 0: the track's
    // 808, PITCH
    crosspad::SampleBank*      bank = nullptr;
    crosspad::InstrumentParams notes;
};

class StudioSampler {
public:
    static constexpr uint8_t  kDrumVoices = 12, kSliceVoices = 4, kNoteVoices = 4;
    /// Blocks in the ring of a voice past its head.
    static constexpr uint8_t  kRingBlocks = 6;
    /// The sample uncut, as a pad: what it is cut to by hand.
    static constexpr uint8_t  kWhole = kPads;

    /// @p live: its voices in internal RAM, where the render finds them fast.
    [[gnu::cold]] explicit StudioSampler(bool live = false);
    ~StudioSampler();
    StudioSampler(const StudioSampler&) = delete;
    StudioSampler& operator=(const StudioSampler&) = delete;
    /// False when there was no memory for the engines: it is then silent.
    bool ok() const { return drums_ && slices_ && notes_[0] && notes_[1] && own_[0]; }

    // ── the loader ───────────────────────────────────────────────────────
    /// Before it plays: the rings' pool, and who makes it larger when voices wait for one.
    void setCard(crosspad::BlockPool* pool, void (*grow)(uint32_t blocks) = nullptr);
    /// Before it plays: where @p track (drums, slices) keeps its heads.
    void setStore(uint8_t track, crosspad::SampleStore* store);
    /// Pad @p pad of the drums or the slices is @p next from its next hit.
    [[gnu::cold]] bool setPad(uint8_t track, uint8_t pad, const crosspad::KitPad& next, uint8_t seq = 0);
    /// Sequence @p seq has pads of its own from now on, those it plays now; false without the memory.
    [[gnu::cold]] bool own(uint8_t seq);
    /// ... or none again: it sounds as the first, its heads are free to go.
    [[gnu::cold]] void disown(uint8_t seq);
    /// Any thread: @p seq sounds as @p as does, at once; until own() or setPad() makes it its own.
    void follow(uint8_t seq, uint8_t as);
    void setVoices(uint8_t track, uint8_t cap);
    /// The 808 or PITCH plays @p bank; false when the one before may still be read (it is not to be freed).
    bool setBank(uint8_t track, crosspad::SampleBank* bank, const crosspad::InstrumentParams& p);
    /// All of it, before it plays (an export's).
    [[gnu::cold]] void load(uint8_t track, const TrackSounds& s);
    /// The file kWhole plays in @p seq, its first @p frames at @p rate; nothing with nullptr.
    void setWhole(const char* path, uint32_t rate, uint32_t frames, uint8_t seq = 0);
    /// Frees the heads nothing plays any more; true when none is left waiting.
    [[gnu::cold]] bool sweep(uint8_t track);
    /// What sounds on @p track fades out now (drums, slices and the whole sample).
    void hush(uint8_t track);
    bool wholeBusy() const { return slices_ && slices_->previewBusy(); }

    /// Any thread: drum pad @p pad's mix.
    [[gnu::cold]] void setPadMix(uint8_t pad, const PadMix& m, uint8_t seq = 0);
    /// Where the whole sample sounds now, in its frames; -1 when it does not.
    int32_t wholeAt() const { return wholeAt_.load(std::memory_order_relaxed); }
    /// The render is over its budget: no voice more than sound now.
    void setOverloaded(bool on);
    /// What pad @p pad plays now in @p seq, a drum pad without its place in the mix.
    crosspad::KitPad padNow(uint8_t track, uint8_t pad, uint8_t seq = 0) const;

    // ── the card ─────────────────────────────────────────────────────────
    /// A pass of the streaming, from one task.
    void serviceStreams();
    /// Off the clock: until every voice has @p frames of output ahead of it.
    void serviceAhead(uint32_t frames);
    /// Once nothing renders any more: every voice and ring back.
    void closeStreams();
    /// Times a voice went short, the card being late or no ring being left.
    uint32_t starved() const;

    // ── the render ───────────────────────────────────────────────────────
    void setOutputRate(uint32_t rate);
    /// @p id: a pad (drums, slices) or a note (808, PITCH), @p offset frames into the next block.
    void trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset, uint8_t seq = 0);
    void release(uint8_t track, uint8_t id, uint32_t offset);
    /// Adds a block into interleaved stereo @p out, each track at its @p gain
    /// (0 silences it and its voices still run).
    void render(float* out, uint32_t frames, const float gain[kTracks]);
    /// The same, a track at a time: every track once, then endBlock().
    void renderTrack(uint8_t track, float* out, uint32_t frames, float gain);
    void endBlock() { queued_ = 0; }
    uint8_t active() const;

private:
    using Drums  = crosspad::SamplerEngineWithVoices<kDrumVoices + crosspad::SamplerEngineBase::kFadeSlots>;
    using SliceE = crosspad::SamplerEngineWithVoices<kSliceVoices + crosspad::SamplerEngineBase::kFadeSlots>;
    static constexpr uint32_t kMaxBlock = 256;     ///< frames rendered in one piece
    static constexpr int kMaxQueued = 96;
    struct Queued {
        uint32_t offset;
        uint8_t  track, id, vel;    ///< vel 0: a release
        uint8_t  seq;
    };
    /// A sequence's pads and its sample uncut.
    struct Look {
        crosspad::SamplerKit kit[2];
        std::atomic<float> gain[kPads], pan[kPads];    ///< the drum pads' as the kit has them
        char whole[crosspad::SampleStore::kMaxPath] = {};
        std::atomic<bool> hasWhole{false};
        uint32_t wholeRate = 44100, wholeFrames = 0;
        Look();
    };
    Look* look(uint8_t seq) const { return of_[seq < kSeqs ? seq : 0].load(std::memory_order_acquire); }

    crosspad::SamplerEngineBase* engine(uint8_t track) const {
        return track == kDrums ? static_cast<crosspad::SamplerEngineBase*>(drums_)
             : track == kSample ? static_cast<crosspad::SamplerEngineBase*>(slices_) : nullptr;
    }
    void queue(const Queued& q);
    void play(const Queued& q);
    void mixPiece(uint8_t track, float* out, uint32_t frames, float gain);
    float mixedGain(const Look& l, uint8_t pad, uint8_t seq) const;
    float mixedPan(const Look& l, uint8_t pad, uint8_t seq) const;

    Drums*  drums_ = nullptr;
    SliceE* slices_ = nullptr;
    crosspad::PitchedInstrument* notes_[2] = {};
    Look* own_[kSeqs] = {};                   ///< kept once made: the render may be reading it
    std::atomic<Look*> of_[kSeqs] = {};       ///< what each sequence plays
    std::atomic<uint8_t> playing_{0};         ///< the sequence of the last drum hit
    crosspad::SampleStore* store_[2] = {};
    crosspad::BlockPool* pool_ = nullptr;
    void (*grow_)(uint32_t) = nullptr;
    std::atomic<uint8_t> level_[kSeqs][kPads];
    std::atomic<int8_t>  pan_[kSeqs][kPads] = {}, semis_[kSeqs][kPads] = {};

    std::atomic<float> wholeStep_{1.0f};
    double wholePos_ = 0;
    std::atomic<int32_t> wholeAt_{-1};
    uint32_t outRate_ = 44100;

    Queued q_[kMaxQueued];
    int    queued_ = 0;
    alignas(16) float piece_[kMaxBlock * 2];
};

} // namespace beatflow
