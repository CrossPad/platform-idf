// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/MasterBus.hpp"

#include <algorithm>
#include <cmath>
#include <new>

namespace beatflow {

namespace {
constexpr float kPi = 3.14159265f;
constexpr float kCeiling = 0.97f;
constexpr uint32_t kSub = 16;              // frames the compressor's gain is worked out for at a time
constexpr uint32_t kEdge = 96;             // a loop's edges fade over this: no click

/// Saturation: straight when quiet, flat at 1 from 1.5 on.
inline float sat(float x) {
    x = x > 1.5f ? 1.5f : x < -1.5f ? -1.5f : x;
    return x - (4.0f / 27.0f) * x * x * x;
}
inline int16_t toPcm(float x) { return (int16_t)(32767.0f * (x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x)); }
inline float fromPcm(int16_t x) { return (float)x * (1.0f / 32768.0f); }
float onePole(float hz, uint32_t rate) { return 1.0f - std::exp(-2.0f * kPi * hz / (float)rate); }
constexpr uint16_t bit(uint8_t fx) { return (uint16_t)(1u << fx); }
constexpr uint16_t kLoops = bit(kFxStutter4) | bit(kFxStutter8) | bit(kFxStutter16) | bit(kFxStutter32) | bit(kFxReverse);
} // namespace

MasterBus::~MasterBus() {
    delete[] past_;
    delete[] line_;
}

bool MasterBus::enableFx() {
    if (past_ && line_) return true;
    past_ = new (std::nothrow) int16_t[kRing * 2]();
    line_ = new (std::nothrow) int16_t[kRing * 2]();
    if (past_ && line_) return true;
    delete[] past_;
    delete[] line_;
    past_ = line_ = nullptr;
    return false;
}

void MasterBus::set(const MasterSettings& s) {
    for (int i = 0; i < kMasterKnobs; ++i) knob_[i].store(std::min<uint8_t>(s.knob[i], 100), std::memory_order_relaxed);
    on_.store(s.on, std::memory_order_relaxed);
}

void MasterBus::holdFx(uint8_t fx, bool on) {
    if (fx >= kMasterFxCount) return;
    if (on) held_.fetch_or(bit(fx), std::memory_order_relaxed);
    else held_.fetch_and((uint16_t)~bit(fx), std::memory_order_relaxed);
}

void MasterBus::process(float* io, uint32_t frames, uint32_t beat, uint32_t pos) {
    const uint16_t held = fx();
    beat = std::max<uint32_t>(beat, 64);
    if (held || was_ || wet_ > 0.001f || cut_ < 0.999f || gate_ < 0.999f) {
        performance(io, frames, beat, pos, held);
    } else if (past_) {
        for (uint32_t i = 0; i < frames; ++i, ++w_) {
            past_[2 * (w_ & (kRing - 1))] = toPcm(io[2 * i]);
            past_[2 * (w_ & (kRing - 1)) + 1] = toPcm(io[2 * i + 1]);
        }
    }
    if (line_ && (held & (bit(kFxEcho) | bit(kFxDub)) || tail_)) echo(io, frames, beat, held);
    was_ = held;
    if (on_.load(std::memory_order_relaxed)) master(io, frames);
    float p = 0;
    for (uint32_t i = 0; i < 2 * frames; ++i) p = std::max(p, std::fabs(io[i]));
    if (p > peak_.load(std::memory_order_relaxed)) peak_.store(p, std::memory_order_relaxed);
}

void MasterBus::performance(float* io, uint32_t frames, uint32_t beat, uint32_t pos, uint16_t held) {
    const float amt = (float)amount_.load(std::memory_order_relaxed) / 100.0f;
    const uint16_t loops = past_ ? held & kLoops : 0;
    const bool tape = past_ && (held & bit(kFxTapeStop)) && !loops;
    if (loops && !(was_ & kLoops)) {          // what was just heard, over and over
        loopAt_ = w_;
        loopPos_ = 0;
    }
    if (tape && !(was_ & bit(kFxTapeStop))) {
        tapeLag_ = 1.0f;
        tapeSpeed_ = 1.0f;
    }
    // The shortest stutter held wins; reversed when REVERSE is held with it.
    uint32_t len = beat;
    if (loops & bit(kFxStutter8)) len = beat / 2;
    if (loops & bit(kFxStutter16)) len = beat / 4;
    if (loops & bit(kFxStutter32)) len = beat / 8;
    len = std::clamp<uint32_t>(len, 2 * kEdge, kRing - 1024);
    const bool back = loops & bit(kFxReverse);
    if (loopPos_ >= len) loopPos_ = 0;
    const float wetStep = 1.0f / 128.0f, tapeStep = 1.0f / (0.7f * (float)rate_);

    // Filters: from open to nearly shut with the amount.
    auto coeff = [&](float hz) { return 2.0f * std::sin(kPi * std::min(hz, (float)rate_ * 0.16f) / (float)rate_); };
    const float fLp = coeff(9000.0f * std::pow(0.02f, amt)), fHp = coeff(80.0f * std::pow(60.0f, amt));
    const float fPhoneHp = coeff(500.0f), fPhoneLp = coeff(2600.0f);
    const uint32_t hold = 1 + (uint32_t)(amt * 14.0f);
    const float bits = std::exp2(9.0f - 5.0f * amt);
    const uint32_t gateLen = held & bit(kFxGate16) ? beat / 4 : beat / 2;
    const bool gating = held & (bit(kFxGate8) | bit(kFxGate16));
    auto svf = [](float (&z)[2], float x, float f, bool high) {
        z[0] += f * z[1];
        const float h = x - z[0] - 1.1f * z[1];
        z[1] += f * h;
        return high ? h : z[0];
    };

    for (uint32_t i = 0; i < frames; ++i) {
        float x[2] = {io[2 * i], io[2 * i + 1]};
        if (past_ && !loops) {                // a loop keeps what it plays from being written over
            past_[2 * (w_ & (kRing - 1))] = toPcm(x[0]);
            past_[2 * (w_ & (kRing - 1)) + 1] = toPcm(x[1]);
            ++w_;
        }
        float y[2] = {0, 0};
        if (loops) {
            const uint32_t at = loopAt_ - len + (back ? len - 1 - loopPos_ : loopPos_);
            const uint32_t edge = std::min(loopPos_, len - 1 - loopPos_);
            const float g = edge < kEdge ? (float)edge / (float)kEdge : 1.0f;
            for (int c = 0; c < 2; ++c) y[c] = fromPcm(past_[2 * (at & (kRing - 1)) + c]) * g;
            if (++loopPos_ >= len) loopPos_ = 0;
        } else if (tape) {
            const float whole = std::floor(tapeLag_), f = tapeLag_ - whole;
            const uint32_t at = w_ - 1 - (uint32_t)whole;
            const float g = std::min(1.0f, tapeSpeed_ * 6.0f);
            for (int c = 0; c < 2; ++c)
                y[c] = (fromPcm(past_[2 * (at & (kRing - 1)) + c]) * (1.0f - f) + fromPcm(past_[2 * ((at - 1) & (kRing - 1)) + c]) * f) * g;
            tapeSpeed_ = std::max(0.0f, tapeSpeed_ - tapeStep);
            tapeLag_ = std::min(tapeLag_ + 1.0f - tapeSpeed_, (float)(kRing - 8));
        }
        const bool wetNow = loops || tape;
        wet_ = wetNow ? std::min(1.0f, wet_ + wetStep) : std::max(0.0f, wet_ - wetStep);
        for (int c = 0; c < 2; ++c) x[c] = x[c] * (1.0f - wet_) + y[c] * wet_;

        if (held & bit(kFxLowpass)) for (int c = 0; c < 2; ++c) x[c] = svf(svf_[0][c], x[c], fLp, false);
        if (held & bit(kFxHighpass)) for (int c = 0; c < 2; ++c) x[c] = svf(svf_[1][c], x[c], fHp, true);
        if (held & bit(kFxPhone))
            for (int c = 0; c < 2; ++c) x[c] = 1.6f * sat(2.0f * svf(svf_[2][c], svf(svf_[1][c], x[c], fPhoneHp, true), fPhoneLp, false));
        if (held & bit(kFxCrush)) {
            if (!crushLeft_) {
                for (int c = 0; c < 2; ++c) crush_[c] = std::round(x[c] * bits) / bits;
                crushLeft_ = hold;
            }
            --crushLeft_;
            x[0] = crush_[0];
            x[1] = crush_[1];
        }
        const uint32_t at = pos + i;
        float g = 1.0f;
        if (gating) g = at % gateLen < gateLen / 2 ? 1.0f : 0.0f;
        if (held & bit(kFxPump)) {            // out of the way of every beat, back by its end
            const float ph = (float)(at % beat) / (float)beat;
            g *= std::min(1.0f, 0.08f + 1.5f * ph * ph + 0.5f * ph);
        }
        gate_ += (g - gate_) * 0.02f;
        cut_ += ((held & bit(kFxCut) ? 0.0f : 1.0f) - cut_) * 0.01f;
        io[2 * i] = x[0] * gate_ * cut_;
        io[2 * i + 1] = x[1] * gate_ * cut_;
    }
    for (auto& f : svf_)
        for (auto& c : f)
            for (float& z : c)
                if (!(std::fabs(z) < 8.0f)) z = 0.0f;   // a filter that ran away starts again
}

/* Dotted eighths, side to side. Only what is played while the pad is held
 * goes in; what is in rings on after it. */
void MasterBus::echo(float* io, uint32_t frames, uint32_t beat, uint16_t held) {
    const bool dub = held & bit(kFxDub), in = held & (bit(kFxEcho) | bit(kFxDub));
    const float amt = (float)amount_.load(std::memory_order_relaxed) / 100.0f;
    const uint32_t d = std::min<uint32_t>(beat * 3 / 4, kRing - 1);
    const float fb = dub ? 0.72f + 0.16f * amt : 0.35f + 0.3f * amt, send = in ? 0.4f + 0.5f * amt : 0.0f;
    const float lp = dub ? 0.16f : 0.5f;
    if (in) tail_ = rate_ * 8;
    for (uint32_t i = 0; i < frames; ++i, ++lw_) {
        const uint32_t r = 2 * ((lw_ - d) & (kRing - 1)), at = 2 * (lw_ & (kRing - 1));
        const bool there = rung_ >= d;
        const float l = there ? fromPcm(line_[r]) : 0.0f, rr = there ? fromPcm(line_[r + 1]) : 0.0f;
        if (rung_ < kRing) ++rung_;
        dubLp_[0] += (l - dubLp_[0]) * lp;
        dubLp_[1] += (rr - dubLp_[1]) * lp;
        const float m = 0.5f * (io[2 * i] + io[2 * i + 1]) * send;
        line_[at] = toPcm(sat(m + dubLp_[1] * fb));
        line_[at + 1] = toPcm(sat(dubLp_[0] * fb));
        io[2 * i] += dubLp_[0];
        io[2 * i + 1] += dubLp_[1];
    }
    tail_ = tail_ > frames ? tail_ - frames : 0;
    if (!tail_) rung_ = 0;
}

void MasterBus::master(float* io, uint32_t frames) {
    auto k = [this](MasterKnob n) { return (float)knob_[n].load(std::memory_order_relaxed) / 100.0f; };
    const float press = k(kPress), drive = k(kDrive);
    const float gLow = std::pow(10.0f, (k(kLow) - 0.5f) * 0.9f) - 1.0f;      // +-9 dB
    const float gHigh = std::pow(10.0f, (k(kHigh) - 0.5f) * 0.9f) - 1.0f;
    const float side = 2.0f * k(kWidth), loud = std::pow(10.0f, (k(kLoud) - 0.5f) * 1.2f);   // +-12 dB
    const float aLow = onePole(140.0f, rate_), aHigh = onePole(5200.0f, rate_);
    const float pre = 1.0f + 5.0f * drive, post = std::pow(pre, -0.62f);
    const float att = 1.0f - std::exp(-(float)kSub / (0.008f * (float)rate_)), rel = 1.0f - std::exp(-(float)kSub / (0.110f * (float)rate_));
    const float limRel = std::exp(-1.0f / (0.080f * (float)rate_));
    constexpr float kThreshold = 0.14f;
    for (uint32_t at = 0; at < frames; at += kSub) {
        const uint32_t n = std::min(kSub, frames - at);
        float* b = io + 2 * at;
        float loudest = 0;
        for (uint32_t i = 0; i < n; ++i) {
            for (int c = 0; c < 2; ++c) {
                float x = b[2 * i + c];
                lowLp_[c] += (x - lowLp_[c]) * aLow;
                highLp_[c] += (x - highLp_[c]) * aHigh;
                x += gLow * lowLp_[c] + gHigh * (x - highLp_[c]);
                if (drive > 0.0f) x = sat(x * pre) * post;
                b[2 * i + c] = x;
                loudest = std::max(loudest, std::fabs(x));
            }
        }
        /* Beside the dry beat, one squeezed hard: the hits keep their front,
         * what rings between them comes up. */
        env_ += (loudest - env_) * (loudest > env_ ? att : rel);
        const float squeezed = env_ > kThreshold ? std::pow(kThreshold / env_, 0.85f) : 1.0f;
        const float want = (1.0f - 0.45f * press) + press * 1.9f * squeezed;
        const float step = (want - compGain_) / (float)n;
        for (uint32_t i = 0; i < n; ++i) {
            compGain_ += step;
            const float g = compGain_ * loud;
            const float m = 0.5f * (b[2 * i] + b[2 * i + 1]) * g, s = 0.5f * (b[2 * i] - b[2 * i + 1]) * g * side;
            const float l = m + s, r = m - s;
            lim_ = std::max({std::fabs(l), std::fabs(r), lim_ * limRel});
            const float lg = lim_ > kCeiling ? kCeiling / lim_ : 1.0f;
            b[2 * i] = l * lg;
            b[2 * i + 1] = r * lg;
        }
    }
}

} // namespace beatflow
