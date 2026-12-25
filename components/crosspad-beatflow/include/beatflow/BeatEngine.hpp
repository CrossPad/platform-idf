// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Beat Flow's sequencer, run inside the audio render: the render is the one
 * writer of the beat's events, so nothing is locked. Pads and the screen hand
 * it hits and commands through two single-producer rings; the screen reads
 * the events back through a sequence count (readSeq()).
 *
 * Recording is always an overdub: a hit lands in its track at once, marked
 * fresh so the pass it was played in does not play it a second time; at the
 * loop's end the marks go and the pass is one UNDO step. */

#include "beatflow/BeatTypes.hpp"

#include <atomic>
#include <cstdint>

namespace beatflow {

/// What the sequencer plays through: the node that owns the sounds.
class ISounds {
public:
    virtual ~ISounds() = default;
    /// @p track's @p id (pad, slice, note) at @p vel, @p offset frames into
    /// the block being rendered.
    virtual void trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset) = 0;
    /// A held note ends (808, PITCH).
    virtual void release(uint8_t track, uint8_t id, uint32_t offset) = 0;
    /// The metronome, on a beat; @p downbeat on a bar's first.
    virtual void click(bool downbeat, uint32_t offset) = 0;
    /// A frozen track's audio: @p frames stereo frames from @p pcm, at
    /// @p offset into the block.
    virtual void stream(uint8_t track, const int16_t* pcm, uint32_t offset, uint32_t frames) {
        (void)track; (void)pcm; (void)offset; (void)frames;
    }
};

/// A pad's hit or release, from the pads' task.
struct Hit {
    uint8_t track = 0;
    uint8_t id    = 0;
    uint8_t vel   = 0;   ///< 0: release
};

enum class CmdType : uint8_t {
    Play, Stop, Record, SetBpm, SetSwing, SetQuant, Queue, Select, NewSeq, CopySeq,
    SetBars, Rename, Undo, ClearPad, ClearTrack, Mute, Solo, Chain, ChainAdd, ChainClear,
    Metronome, Load,
    Freeze,   ///< a: the track; ptr: a FrozenAudio (nullptr: thaw)
};

struct Cmd {
    CmdType type{};
    uint8_t a = 0, b = 0;
    float   f = 0.0f;
    char    text[12] = {};
    const void* ptr = nullptr;   ///< Load: a Beat to copy in
};

/// The whole beat as a file holds it (BeatFile): what Load copies in.
struct BeatData {
    float     bpm      = 90.0f;
    uint8_t   swing    = 0;          ///< 0..100
    Quant     quant    = Quant::Sixteenth;
    Seq       seqs[kSeqs];
    ChainStep chain[kChainMax];
    uint8_t   chainLen = 0;
};

class BeatEngine {
public:
    BeatEngine();

    void setSounds(ISounds* s) { sounds_ = s; }
    void setSampleRate(uint32_t sr);

    // ── producers ────────────────────────────────────────────────────────
    /// The pads' task; false when the ring is full.
    bool pushHit(const Hit& h);
    /// The screen's thread; false when the ring is full.
    bool pushCmd(const Cmd& c);

    // ── the render ───────────────────────────────────────────────────────
    /// One block: commands, hits (played at once, recorded when armed), the
    /// sequence's events in the block, the loop's end.
    void process(uint32_t frames);

    // ── readers (any thread) ─────────────────────────────────────────────
    struct Status {
        bool    playing  = false;
        int8_t  rec      = -1;      ///< the track recording, -1 none
        uint8_t current  = 0;       ///< the sequence playing (or edited, stopped)
        int8_t  queued   = -1;
        uint8_t chainPos = 0;
        bool    chainOn  = false;
        float   bpm      = 90.0f;
        uint8_t swing    = 0;
        Quant   quant    = Quant::Sixteenth;
        uint16_t tick    = 0;       ///< in the current sequence
        uint8_t bars     = 2;
        bool    metronome = true;
        bool    mute[kTracks] = {};
        bool    solo[kTracks] = {};
        uint16_t undoSteps = 0;
        uint32_t gen     = 0;       ///< moves with every write to the events (a loop's end too)
        uint32_t edits   = 0;       ///< moves only when the beat itself changed: what a save is due on
        const FrozenAudio* frozen[kTracks] = {};   ///< what the engine holds (free the rest)
        bool    frozenLive[kTracks] = {};          ///< ... and plays now
    };
    Status status() const;
    /// A consistent copy of sequence @p s; false out of range.
    bool readSeq(int s, Seq& out) const;
    /// Sequence @p s without its events: what a slot on screen shows.
    struct SeqInfo {
        char    name[12] = {};
        uint8_t bars = 2;
        bool    used = false;
        uint16_t events = 0;   ///< on all its tracks
    };
    bool readSeqInfo(int s, SeqInfo& out) const;
    /// The chain; @p out holds kChainMax steps. Its length.
    uint8_t readChain(ChainStep* out) const;
    /// A consistent copy of the whole beat (for a save).
    void readBeat(BeatData& out) const;
    /// The track sounds now: not muted, not left out by a solo.
    bool audible(uint8_t track) const;
    /// Frames of sequence @p s's loop at the tempo and rate set now.
    uint32_t loopFrames(int s) const;
    /// The render's: frames a quarter, and into the loop.
    uint32_t beatFrames() const { return tickToSample(kPpq); }
    uint32_t position() const { return pos_; }

private:
    struct UndoEntry { uint8_t seq, track; uint16_t first, count; };
    static constexpr int kHitRing = 64, kCmdRing = 32, kUndoMax = 32, kUndoPool = 4096;

    void runCmd(const Cmd& c);
    void runHit(const Hit& h);
    void fireRange(uint32_t a, uint32_t b, uint32_t base);
    void loopEnd();
    void endPass();
    /// Ends the held notes of @p track (all with 0xFF).
    void releaseHeld(uint8_t track, uint32_t offset);
    bool frozenNow(uint8_t track) const;
    /// Drops the freeze of @p track (all with 0xFF) in sequence @p seq.
    void thaw(uint8_t seq, uint8_t track);
    uint32_t tickToSample(uint32_t tick) const;
    uint32_t loopSamples() const;
    uint16_t nowTick() const;
    void beginWrite() { gen_.fetch_add(1, std::memory_order_acq_rel); }
    void endWrite()   { gen_.fetch_add(1, std::memory_order_release); }

    ISounds* sounds_ = nullptr;
    uint32_t sr_ = 44100;
    uint64_t sptQ16_ = 0;          ///< samples a tick, 16.16

    // The beat -- written by the render only.
    BeatData beat_;
    // Transport (render).
    bool     playing_ = false;
    int8_t   rec_ = -1;
    uint8_t  cur_ = 0;
    int8_t   queued_ = -1;
    bool     chainOn_ = false;
    uint8_t  chainPos_ = 0, chainLeft_ = 0;
    uint32_t pos_ = 0;             ///< samples into the loop
    bool     metronome_ = true;
    bool     mute_[kTracks] = {}, solo_[kTracks] = {};
    bool     passHits_ = false;    ///< the pass under way recorded something
    uint16_t passFirst_ = 0;       ///< its first event in the undo pool
    // Held notes (808, PITCH): track, id, the tick it started, frames left (sequenced) or 0 (a finger's).
    struct Held { uint8_t track; uint8_t id; bool live; uint32_t left; uint16_t startTick; };
    static constexpr int kHeldMax = 2 * kPads;
    Held     held_[kHeldMax] = {};
    uint8_t  heldCount_ = 0;
    // Undo: passes, newest last; their events in one pool.
    UndoEntry undo_[kUndoMax] = {};
    uint16_t undoCount_ = 0;
    Event    pool_[kUndoPool];
    uint16_t poolUsed_ = 0;
    const FrozenAudio* frozen_[kTracks] = {};

    // Rings.
    Hit hits_[kHitRing];
    std::atomic<uint32_t> hitHead_{0}, hitTail_{0};
    Cmd cmds_[kCmdRing];
    std::atomic<uint32_t> cmdHead_{0}, cmdTail_{0};

    // Published for readers.
    std::atomic<uint32_t> gen_{0};
    std::atomic<uint32_t> statusGen_{0};
    Status pub_;
    uint32_t edits_ = 0;
    void publish();
};

} // namespace beatflow
