// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* The sequencer and the sounds together: what the audio node runs each
 * block, and what an export runs as fast as it can. The engine plays into the
 * sampler (and the metronome); the tracks' levels and mutes are applied as
 * the voices are summed. */

#include "beatflow/BeatEngine.hpp"
#include "beatflow/MasterBus.hpp"
#include "beatflow/RamSampler.hpp"

#include <atomic>
#include <cstdint>

namespace beatflow {

class BeatPlayer : public ISounds {
public:
    explicit BeatPlayer(BeatEngine& engine);

    BeatEngine& engine() { return e_; }
    RamSampler& sampler() { return s_; }
    /// Everything but the metronome goes through it.
    MasterBus& master() { return m_; }

    /// The render's thread (or before it runs).
    void setRate(uint32_t rate);
    uint32_t rate() const { return rate_; }
    /// Any thread: a track's level, 0..1.
    void setLevel(uint8_t track, float level);
    float level(uint8_t track) const { return track < kTracks ? level_[track].load(std::memory_order_relaxed) : 0.0f; }
    /// Any thread: the metronome may sound (the engine says when).
    void setClickEnabled(bool on) { clickOn_.store(on, std::memory_order_relaxed); }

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
    void click(bool downbeat, uint32_t offset) override;
    void stream(uint8_t track, const int16_t* pcm, uint32_t offset, uint32_t frames) override;

private:
    BeatEngine& e_;
    RamSampler  s_;
    MasterBus   m_;
    uint32_t    idle_ = 0;              ///< the effects' clock while the beat is stopped
    float*      out_ = nullptr;         ///< the block being rendered (for stream())
    float       gainNow_[kTracks] = {};
    uint32_t    rate_ = 44100;
    std::atomic<float> level_[kTracks];
    std::atomic<bool>  clickOn_{true};
    // The metronome: one short sine burst at a time.
    uint32_t clickDelay_ = 0, clickLeft_ = 0;
    float    clickPhase_ = 0, clickInc_ = 0, clickAmp_ = 0, clickDecay_ = 0;
    std::atomic<uint8_t> voices_{0};
    std::atomic<uint16_t> hits_[2] = {};
};

} // namespace beatflow
