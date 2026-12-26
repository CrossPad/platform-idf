// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* The sequencer and the sounds together: what the audio node runs each
 * block, and what an export runs as fast as it can. The engine plays into the
 * sampler (and the metronome); the tracks' levels and mutes are applied as
 * the voices are summed. */

#include "beatflow/BeatEngine.hpp"
#include "beatflow/MasterBus.hpp"
#include "beatflow/Space.hpp"
#include "beatflow/StudioSampler.hpp"
#include "beatflow/TrackEq.hpp"

#include <atomic>
#include <cstdint>

namespace beatflow {

class BeatPlayer : public ISounds {
public:
    /// @p live: the one the audio task renders, its voices in internal RAM.
    [[gnu::cold]] explicit BeatPlayer(BeatEngine& engine, bool live = false);

    BeatEngine& engine() { return e_; }
    StudioSampler& sampler() { return s_; }
    /// Everything but the metronome goes through it.
    MasterBus& master() { return m_; }

    /// The render's thread (or before it runs).
    void setRate(uint32_t rate);
    uint32_t rate() const { return rate_; }
    /// Any thread: a track's level, 0..1.
    void setLevel(uint8_t track, float level);
    float level(uint8_t track) const { return track < kTracks ? level_[track].load(std::memory_order_relaxed) : 0.0f; }
    /// Any thread: a track's equalizer in sequence @p seq, dB a band.
    void setEq(uint8_t track, uint8_t band, int db, uint8_t seq = 0) {
        if (seq < kSeqs && track < kTracks && band < kEqBands) eqDb_[seq][track][band].store((int8_t)(db < -kEqMax ? -kEqMax : db > kEqMax ? kEqMax : db), std::memory_order_relaxed);
    }
    /// Before the render runs: the memory SLICER's SPACE rings in; false without room.
    bool enableSpace() { return space_.enable(); }
    /// What sends into it: each slice, and the sample played whole.
    static constexpr int kSends = kPads + 1;
    /// Any thread: how much each of them sends in sequence @p seq, 0..100.
    void setSpace(const uint8_t (&knob)[kSends], uint8_t seq = 0) {
        for (int i = 0; seq < kSeqs && i < kSends; ++i) spaceKnob_[seq][i].store(knob[i] > 100 ? 100 : knob[i], std::memory_order_relaxed);
    }
    /// Any thread: the pads play as in this sequence, whichever is on; -1: as in that one.
    void setAudition(int seq) { audition_.store((int8_t)(seq < kSeqs ? seq : -1), std::memory_order_relaxed); }
    /// Any thread: the metronome may sound (the engine says when).
    void setClickEnabled(bool on) { clickOn_.store(on, std::memory_order_relaxed); }
    enum ClickSound : uint8_t { kBeep, kWood, kTick, kClickSounds };
    /// Any thread: what it sounds like, @p volume 0..100; @p hear plays one now.
    void setClick(uint8_t sound, uint8_t volume, bool hear) {
        clickSound_.store(sound < kClickSounds ? sound : (uint8_t)kBeep, std::memory_order_relaxed);
        clickVolume_.store(volume, std::memory_order_relaxed);
        if (hear) clickTest_.store(true, std::memory_order_release);
    }

    /// One block into interleaved stereo @p out (added to it).
    void render(float* out, uint32_t frames);

    /// Voices sounding after the last block, the click included.
    uint8_t voices() const { return voices_.load(std::memory_order_relaxed); }
    /// The pads of @p track (drums, sample) played since the last call, a bit each.
    uint16_t takeHits(uint8_t track) {
        return track < 2 ? hits_[track].exchange(0, std::memory_order_relaxed) : 0;
    }

    // ISounds
    void trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset) override;
    void release(uint8_t track, uint8_t id, uint32_t offset) override;
    void click(Click kind, uint32_t offset) override;
    void stream(uint8_t track, const int16_t* pcm, uint32_t offset, uint32_t frames) override;

private:
    static constexpr uint32_t kBlock = 256;     ///< frames rendered at once
    /// A frozen track's audio in the block: a loop's end cuts it in two.
    struct Piece { const int16_t* pcm; uint32_t offset, frames; uint8_t track; };
    static constexpr int kPieces = 3 * kTracks;
    void renderBlock(float* out, uint32_t frames);

    BeatEngine& e_;
    StudioSampler  s_;
    MasterBus   m_;
    uint32_t    idle_ = 0;              ///< the effects' clock while the beat is stopped
    Piece       pieces_[kPieces];
    int         pieceCount_ = 0;
    std::atomic<int8_t> eqDb_[kSeqs][kTracks][kEqBands] = {};
    std::atomic<int8_t> audition_{-1};
    TrackEq     eq_[kTracks];
    std::atomic<uint8_t> spaceKnob_[kSeqs][kSends] = {};
    Space       space_;
    /// The slices begun in the block, in order: from there on their send is the track's.
    struct Begun { uint32_t offset; uint8_t id, seq; };
    static constexpr int kMostBegun = 8;
    Begun       begun_[kMostBegun];
    int         begunCount_ = 0;
    Begun       sending_{0, kPads, 0};  ///< the last one begun
    float       sendNow_ = 0, send_[kBlock];
    void        sends(uint32_t frames, bool frozen);
    alignas(16) float bus_[2 * kBlock];         ///< a track on its way through its equalizer
    uint32_t    rate_ = 44100;
    std::atomic<float> level_[kTracks];
    std::atomic<bool>  clickOn_{true}, clickTest_{false};
    std::atomic<uint8_t> clickSound_{kBeep}, clickVolume_{50};
    // The metronome: one short burst at a time, a sine or (TICK) noise.
    bool     clickNoise_ = false;
    uint32_t clickSeed_ = 1;
    float    clickLast_ = 0;
    uint32_t clickDelay_ = 0, clickLeft_ = 0;
    float    clickPhase_ = 0, clickInc_ = 0, clickAmp_ = 0, clickDecay_ = 0;
    std::atomic<uint8_t> voices_{0};
    std::atomic<uint16_t> hits_[2] = {};
};

} // namespace beatflow
