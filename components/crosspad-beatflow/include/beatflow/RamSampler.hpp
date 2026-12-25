// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Every sound of a beat, played from RAM: each one is a region of a buffer
 * loaded whole, so nothing reads the card while it plays (BEATFLOW.md:
 * "Wszystko gra z RAM"). One pool of voices for the four tracks, started on
 * the frame the sequencer asks, the oldest taken when it is full.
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

#include <atomic>
#include <cstdint>

namespace beatflow {

/// A sample in memory: interleaved 16-bit frames.
struct SampleBuf {
    int16_t* data     = nullptr;
    uint32_t frames   = 0;
    uint8_t  channels = 1;
    uint32_t rate     = 44100;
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
    static constexpr int kTracks = beatflow::kTracks;

    /// Any thread: @p track plays @p set from the next block (nullptr: nothing).
    void publish(uint8_t track, const SoundSet* set);
    /// The set the render has taken for @p track: the one before it is free.
    const SoundSet* acked(uint8_t track) const { return acked_[track].load(std::memory_order_acquire); }

    /// Any thread: drum pad @p pad's mix, from its next hit.
    void setPadMix(uint8_t pad, const PadMix& m);
    /// Where the whole sample sounds now, in its frames; -1 when it does not.
    int32_t wholeAt() const { return wholeAt_.load(std::memory_order_relaxed); }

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
        const int16_t* data = nullptr;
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
    void takeSets();
    Voice* claim();

    std::atomic<const SoundSet*> want_[kTracks] = {};
    std::atomic<const SoundSet*> acked_[kTracks] = {};
    const SoundSet* set_[kTracks] = {};
    Voice    voices_[kVoices];
    uint32_t ages_ = 0;
    uint32_t outRate_ = 44100;
    std::atomic<uint8_t> active_{0};
    std::atomic<int32_t> wholeAt_{-1};
    std::atomic<uint8_t> padLevel_[SoundSet::kSounds];
    std::atomic<int8_t>  padPan_[SoundSet::kSounds], padSemis_[SoundSet::kSounds];
};

} // namespace beatflow
