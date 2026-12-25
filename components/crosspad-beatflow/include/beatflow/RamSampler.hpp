// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Every sound of a beat. A sound begins in RAM -- the whole of a short one,
 * the first part (its head) of a long one -- so a hit never waits for the
 * card; past its head a voice reads a ring that is filled from the card ahead
 * of it (serviceStreams()), as in the sampler's engine and with its parts.
 * One pool of voices for the four tracks, started on the frame the sequencer
 * asks, the oldest taken when it is full.
 *
 * The drums and the sample's slices are a sound a pad. The 808 and PITCH are pitched:
 * its set's sounds are zones, each with the note it was recorded at, and a
 * note plays the nearest zone sped up or slowed down to it -- held while the
 * note is, looping where the zone has a loop, faded out on its release.
 *
 * A track's sounds change by publishing a new SoundSet: the render drops the
 * track's voices whose buffer the new set no longer has and says so (acked()),
 * and only then may the loader free what only the old set pointed at. */

#include "beatflow/BeatTypes.hpp"

#include <crosspad/sampler/StreamWindow.hpp>

#include <atomic>
#include <cstdint>

namespace beatflow {

/// A sound's file on the card (openWav()).
struct WavFile {
    char     path[200] = {};
    uint32_t dataAt = 0, frames = 0, rate = 0;
    uint8_t  channels = 0, bits = 0;
};

/// A sample in memory, interleaved 16-bit frames: whole, or with @c file its
/// frames [at, at + held) while @c frames still says how long all of it is.
struct SampleBuf {
    int16_t* data     = nullptr;
    uint32_t frames   = 0;
    uint8_t  channels = 1;
    uint32_t rate     = 44100;
    const WavFile* file = nullptr;
    uint32_t at = 0, held = 0;

    uint32_t heldEnd() const { return file ? at + held : frames; }
};

/// One pad's sound (or one zone of the bass): a region of a buffer and how it
/// is played.
struct Sound {
    const SampleBuf* buf = nullptr;
    uint32_t start = 0, end = 0;   ///< frames; end exclusive (0: the buffer's end)
    float    gain  = 1.0f;
    float    pan   = 0.0f;         ///< -1..1
    float    ratio = 1.0f;         ///< playback speed (pitch), on top of the rate's
    uint8_t  choke = 0;            ///< 0: none; voices of one group cut each other
    float    root  = 60.0f;        ///< a zone: the note it sounds at ratio 1
    uint32_t loopStart = 0, loopEnd = 0;   ///< a zone: held notes go round [start, end) (end 0: no loop)
};

struct SoundSet {
    static constexpr int kSounds = 16;
    Sound    pad[kSounds];
    /// The sample uncut, played by the id kWhole: what it is cut to by hand.
    static constexpr uint8_t kWhole = kSounds;
    Sound    whole;
    /// Pitched (the bass): pad[] are zones, a trigger's id is a MIDI note.
    bool     pitched = false;
    /// Frames a released note fades over (pitched only).
    uint32_t releaseFrames = 4410;
};

class RamSampler {
public:
    RamSampler();
    static constexpr int kVoices = 24;
    /// Voices past their heads at once, each with a ring of kRingBlocks.
    static constexpr int kStreams = 12;
    static constexpr uint8_t kRingBlocks = 6;
    static constexpr int kTracks = beatflow::kTracks;

    /// Any thread: @p track plays @p set from the next block (nullptr: nothing).
    void publish(uint8_t track, const SoundSet* set);
    /// The set the render has taken for @p track: the one before it is free.
    const SoundSet* acked(uint8_t track) const { return acked_[track].load(std::memory_order_acquire); }

    /// Any thread: drum pad @p pad's mix, from its next hit.
    void setPadMix(uint8_t pad, const PadMix& m);
    /// Where the whole sample sounds now, in its frames; -1 when it does not.
    int32_t wholeAt() const { return wholeAt_.load(std::memory_order_relaxed); }

    // ── the card ─────────────────────────────────────────────────────────
    /// Before it plays: where the rings come from and how the card is read.
    void setCard(crosspad::BlockPool* pool, uint32_t (*read)(const char*, uint32_t, void*, uint32_t)) { pool_ = pool; read_ = read; }
    /// One task: rings given to the voices that need them, filled, given
    /// back. True while there was something to read.
    bool serviceStreams();
    /// The same task, once nothing renders any more: every ring back.
    void closeStreams();
    /// Blocks a voice had to play as silence, the card being late.
    uint32_t starved() const { return starved_.load(std::memory_order_relaxed); }

    // ── the render ───────────────────────────────────────────────────────
    void setOutputRate(uint32_t rate) { outRate_ = rate ? rate : 44100; }
    /// @p id: a pad (drums, slices) or a note (a pitched set).
    void trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset);
    /// A held note of a pitched set ends @p offset frames into the block.
    void release(uint8_t track, uint8_t id, uint32_t offset);
    /// Adds every voice into interleaved stereo @p out, each track at its
    /// @p gain (0 silences it and its voices still run).
    void render(float* out, uint32_t frames, const float gain[kTracks]);
    void stopAll();
    uint8_t active() const { return active_.load(std::memory_order_relaxed); }

private:
    static constexpr uint32_t kNoRelease = 0xFFFFFFFFu;
    struct Voice {
        bool        on = false;
        uint8_t     track = 0, id = 0, choke = 0;
        const int16_t* data = nullptr;      ///< its frames [at, heldEnd)
        uint32_t    at = 0, heldEnd = 0;
        int8_t      stream = -1;
        uint8_t     ch = 1;
        uint64_t    pos = 0, inc = 0;       ///< 32.32 frames
        uint32_t    end = 0;                ///< frames, exclusive
        uint32_t    loopStart = 0, loopEnd = 0;
        uint32_t    delay = 0;              ///< frames of this block before it starts
        uint32_t    relIn = kNoRelease;     ///< frames until its release begins
        float       relStep = 0;
        float       gl = 0, gr = 0;
        float       env = 0, envStep = 0;   ///< the attack's ramp
        float       fade = 1, fadeStep = 0; ///< a cut's or a release's ramp down
        uint32_t    age = 0;
    };
    /* A voice's way past its head. The render starts one (started) and ends it
     * (ended), the card's task closes it (closed): one writer each, so no lock
     * -- free is closed == started. */
    struct Stream {
        std::atomic<uint32_t> started{0}, ended{0}, closed{0};
        std::atomic<uint32_t> play{0};      ///< the frame the voice is on
        WavFile  file;
        uint32_t from = 0, end = 0;
        crosspad::StreamWindow ring;
    };
    int8_t claimStream(const SampleBuf& b, uint32_t end);
    void stop(Voice& v);
    void takeSets();
    Voice* claim();

    std::atomic<const SoundSet*> want_[kTracks] = {};
    std::atomic<const SoundSet*> acked_[kTracks] = {};
    const SoundSet* set_[kTracks] = {};
    Voice    voices_[kVoices];
    Stream   streams_[kStreams];
    crosspad::BlockPool* pool_ = nullptr;
    uint32_t (*read_)(const char*, uint32_t, void*, uint32_t) = nullptr;
    std::atomic<uint32_t> starved_{0};
    uint32_t ages_ = 0;
    uint32_t outRate_ = 44100;
    std::atomic<uint8_t> active_{0};
    std::atomic<int32_t> wholeAt_{-1};
    std::atomic<uint8_t> padLevel_[SoundSet::kSounds];
    std::atomic<int8_t>  padPan_[SoundSet::kSounds], padSemis_[SoundSet::kSounds];
};

} // namespace beatflow
