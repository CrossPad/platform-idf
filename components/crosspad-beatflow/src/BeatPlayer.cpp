// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/BeatPlayer.hpp"

#include <algorithm>
#include <cmath>

namespace beatflow {

namespace {
constexpr float kTwoPi = 6.28318530718f;
/// A click: how long, how high on a bar's first, on a beat, between two.
struct ClickTone { float ms, hz[3]; };
constexpr ClickTone kClicks[] = {{30.0f, {900.0f, 1100.0f, 1600.0f}}, {14.0f, {1500.0f, 1900.0f, 2600.0f}}, {9.0f, {0, 0, 0}}};
constexpr float kClickAmp[] = {0.10f, 0.20f, 0.30f};
} // namespace

BeatPlayer::BeatPlayer(BeatEngine& engine, bool live) : e_(engine), s_(live) {
    for (auto& l : level_) l.store(0.8f, std::memory_order_relaxed);
    e_.setSounds(this);
}

void BeatPlayer::setRate(uint32_t rate) {
    rate_ = rate ? rate : 44100;
    e_.setSampleRate(rate_);
    s_.setOutputRate(rate_);
    m_.setRate(rate_);
    space_.setRate(rate_);
}

void BeatPlayer::setLevel(uint8_t track, float level) {
    if (track < kTracks) level_[track].store(level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level, std::memory_order_relaxed);
}

void BeatPlayer::trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset) {
    const int8_t heard = e_.hitting() ? audition_.load(std::memory_order_relaxed) : (int8_t)-1;
    const uint8_t seq = heard >= 0 ? (uint8_t)heard : e_.current();
    s_.trigger(track, id, vel, offset, seq);
    if (track == kSample && vel && id < kSends) {
        if (begunCount_ == kMostBegun) --begunCount_;
        int at = begunCount_++;
        for (; at > 0 && begun_[at - 1].offset > offset; --at) begun_[at] = begun_[at - 1];
        begun_[at] = Begun{offset, id, seq};
    }
    if (track < 2 && id < 16) hits_[track].fetch_or((uint16_t)(1u << id), std::memory_order_relaxed);
}

void BeatPlayer::release(uint8_t track, uint8_t id, uint32_t offset) {
    s_.release(track, id, offset);
}

void BeatPlayer::click(Click kind, uint32_t offset) {
    if (!clickOn_.load(std::memory_order_relaxed)) return;
    const uint8_t sound = clickSound_.load(std::memory_order_relaxed);
    const ClickTone& t = kClicks[sound];
    clickDelay_ = offset;
    clickLeft_ = (uint32_t)(t.ms * (float)rate_ / 1000.0f);
    clickPhase_ = 0.0f;
    clickInc_ = t.hz[(int)kind] / (float)rate_;
    clickNoise_ = sound == kTick;
    clickLast_ = 0.0f;
    clickAmp_ = kClickAmp[(int)kind] * (float)clickVolume_.load(std::memory_order_relaxed) / 50.0f;
    clickDecay_ = std::exp(-6.0f / (float)clickLeft_);
}

void BeatPlayer::stream(uint8_t track, const int16_t* pcm, uint32_t offset, uint32_t frames) {
    if (pieceCount_ < kPieces && track < kTracks) pieces_[pieceCount_++] = Piece{pcm, offset, frames, track};
}

void BeatPlayer::render(float* out, uint32_t frames) {
    do {
        const uint32_t n = std::min(frames, kBlock);
        renderBlock(out, n);
        out += 2 * (size_t)n;
        frames -= n;
    } while (frames);
}

/* How much of SLICER's track goes into SPACE, a frame each: what the slice
 * sounding sends, from its first frame -- a few of them at the send of the one
 * before would ring under a slice that sends nothing. A knob turned meanwhile
 * gets there in 1.5 ms. What a frozen track plays has its reverb in it already. */
void BeatPlayer::sends(uint32_t frames, bool frozen) {
    constexpr float kStep = 0.7f / 64.0f;
    int next = 0;
    float to = 0;
    auto from = [&](const Begun& b) {
        sending_ = b;
        to = frozen ? 0.0f : Space::sendOf(spaceKnob_[b.seq][b.id].load(std::memory_order_relaxed));
    };
    from(sending_);
    for (uint32_t i = 0; i < frames; ++i) {
        for (; next < begunCount_ && begun_[next].offset <= i; ++next) {
            from(begun_[next]);
            sendNow_ = to;
        }
        sendNow_ += std::clamp(to - sendNow_, -kStep, kStep);
        send_[i] = sendNow_;
    }
    while (next < begunCount_) from(begun_[next++]);     // past the block: from the next one on
}

void BeatPlayer::renderBlock(float* out, uint32_t frames) {
    const uint32_t at = e_.position();
    pieceCount_ = 0;
    e_.process(frames);
    const uint8_t seq = e_.current();         // one that begins within the block has its equalizer from the block's start
    for (uint8_t t = 0; t < kTracks; ++t) {
        const float level = level_[t].load(std::memory_order_relaxed);
        int8_t db[kEqBands];
        for (int b = 0; b < kEqBands; ++b) db[b] = eqDb_[seq][t][b].load(std::memory_order_relaxed);
        eq_[t].set(db, rate_);
        uint8_t room = 0;                     // as large as the sequence of the last slice has it
        const uint8_t of = begunCount_ ? begun_[begunCount_ - 1].seq : sending_.seq;
        for (int i = 0; t == kSample && i < kSends; ++i) room = std::max(room, spaceKnob_[of][i].load(std::memory_order_relaxed));
        const bool eq = eq_[t].active(), space = t == kSample && space_.active(room);
        bool frozen = false;
        float* to = eq || space ? bus_ : out;
        if (eq || space) std::fill(bus_, bus_ + 2 * (size_t)frames, 0.0f);
        for (int k = 0; k < pieceCount_; ++k) {
            const Piece& p = pieces_[k];
            if (p.track != t) continue;
            frozen = true;
            const float g = level * (1.0f / 32768.0f);
            float* o = to + 2 * (size_t)p.offset;
            for (uint32_t i = 0; i < 2 * p.frames; ++i) o[i] += (float)p.pcm[i] * g;
        }
        s_.renderTrack(t, to, frames, e_.audible(t) ? level : 0.0f);
        if (t == kSample) {
            sends(frames, frozen);
            begunCount_ = 0;
        }
        if (!eq && !space) continue;
        if (eq) eq_[t].process(bus_, frames);
        if (space) space_.process(bus_, frames, room, send_);
        for (uint32_t i = 0; i < 2 * frames; ++i) out[i] += bus_[i];
    }
    s_.endBlock();
    if (clickTest_.exchange(false, std::memory_order_acquire)) click(Click::Bar, 0);
    idle_ = e_.position() == at ? idle_ + frames : 0;
    m_.process(out, frames, e_.beatFrames(), idle_ ? idle_ : at);
    uint8_t n = s_.active();
    if (clickLeft_) {
        ++n;
        uint32_t i = clickDelay_ < frames ? clickDelay_ : frames;
        clickDelay_ -= i;
        for (; i < frames && clickLeft_; ++i, --clickLeft_) {
            float x;
            if (clickNoise_) {            // what is new in white noise: the highs
                clickSeed_ = clickSeed_ * 1664525u + 1013904223u;
                const float n = (float)(int32_t)clickSeed_ * (1.0f / 2147483648.0f);
                x = clickAmp_ * (n - clickLast_);
                clickLast_ = n;
            } else {
                x = clickAmp_ * std::sin(kTwoPi * clickPhase_);
            }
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
