// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/BeatPlayer.hpp"

#include <cmath>

namespace beatflow {

namespace {
constexpr float kTwoPi = 6.28318530718f;
constexpr float kClickMs = 30.0f;
} // namespace

BeatPlayer::BeatPlayer(BeatEngine& engine) : e_(engine) {
    for (auto& l : level_) l.store(0.8f, std::memory_order_relaxed);
    e_.setSounds(this);
}

void BeatPlayer::setRate(uint32_t rate) {
    rate_ = rate ? rate : 44100;
    e_.setSampleRate(rate_);
    s_.setOutputRate(rate_);
    m_.setRate(rate_);
}

void BeatPlayer::setLevel(uint8_t track, float level) {
    if (track < kTracks) level_[track].store(level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level, std::memory_order_relaxed);
}

void BeatPlayer::trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset) {
    s_.trigger(track, id, vel, offset);
    if (track < 2 && id < 16) hits_[track].fetch_or((uint16_t)(1u << id), std::memory_order_relaxed);
}

void BeatPlayer::release(uint8_t track, uint8_t id, uint32_t offset) {
    s_.release(track, id, offset);
}

void BeatPlayer::click(bool downbeat, uint32_t offset) {
    if (!clickOn_.load(std::memory_order_relaxed)) return;
    clickDelay_ = offset;
    clickLeft_ = (uint32_t)(kClickMs * (float)rate_ / 1000.0f);
    clickPhase_ = 0.0f;
    clickInc_ = (downbeat ? 1600.0f : 1100.0f) / (float)rate_;
    clickAmp_ = downbeat ? 0.30f : 0.20f;
    clickDecay_ = std::exp(-6.0f / (float)clickLeft_);
}

void BeatPlayer::stream(uint8_t track, const int16_t* pcm, uint32_t offset, uint32_t frames) {
    if (!out_ || track >= kTracks) return;
    const float g = gainNow_[track] * (1.0f / 32768.0f);
    float* o = out_ + 2 * (size_t)offset;
    for (uint32_t i = 0; i < 2 * frames; ++i) o[i] += (float)pcm[i] * g;
}

void BeatPlayer::render(float* out, uint32_t frames) {
    for (uint8_t t = 0; t < kTracks; ++t) gainNow_[t] = level_[t].load(std::memory_order_relaxed);
    out_ = out;
    const uint32_t at = e_.position();
    e_.process(frames);
    out_ = nullptr;
    float gain[kTracks];
    for (uint8_t t = 0; t < kTracks; ++t) gain[t] = e_.audible(t) ? gainNow_[t] : 0.0f;
    s_.render(out, frames, gain);
    idle_ = e_.position() == at ? idle_ + frames : 0;
    m_.process(out, frames, e_.beatFrames(), idle_ ? idle_ : at);
    uint8_t n = s_.active();
    if (clickLeft_) {
        ++n;
        uint32_t i = clickDelay_ < frames ? clickDelay_ : frames;
        clickDelay_ -= i;
        for (; i < frames && clickLeft_; ++i, --clickLeft_) {
            const float x = clickAmp_ * std::sin(kTwoPi * clickPhase_);
            out[2 * i] += x;
            out[2 * i + 1] += x;
            clickPhase_ += clickInc_;
            if (clickPhase_ >= 1.0f) clickPhase_ -= 1.0f;
            clickAmp_ *= clickDecay_;
        }
    }
    voices_.store(n, std::memory_order_relaxed);
}

} // namespace beatflow
