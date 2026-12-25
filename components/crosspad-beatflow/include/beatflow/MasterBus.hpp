// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* The whole beat's sound after the mix (MIX → MASTER and FX): sixteen effects
 * to perform with, held on the pads and in time with the beat, then the
 * mastering -- low and high shelves, drive, a compressor mixed in beside the
 * dry beat, width, loudness -- into a limiter.
 *
 * The knobs are atomics any thread sets; the rest is the render's. The
 * effects that look back (stutters, reverse, tape stop, echoes) need their
 * memory from enableFx(); without it, as in an export, they do nothing. */

#include <atomic>
#include <cstdint>

namespace beatflow {

enum MasterKnob : uint8_t { kPress = 0, kDrive, kLow, kHigh, kWidth, kLoud, kMasterKnobs };

struct MasterSettings {
    /// 0..100. kLow, kHigh, kWidth, kLoud do nothing at 50; kPress, kDrive at 0.
    uint8_t knob[kMasterKnobs] = {35, 15, 50, 50, 50, 50};
    bool    on = true;
};

/// In the pads' order, pad 1 first.
enum MasterFx : uint8_t {
    kFxLowpass = 0, kFxHighpass, kFxPhone, kFxCrush,
    kFxStutter4, kFxStutter8, kFxStutter16, kFxStutter32,
    kFxTapeStop, kFxReverse, kFxGate8, kFxGate16,
    kFxEcho, kFxDub, kFxPump, kFxCut,
    kMasterFxCount
};

class MasterBus {
public:
    ~MasterBus();
    /// Before the render runs: the memory the effects look back into; false without room.
    bool enableFx();
    void setRate(uint32_t rate) { rate_ = rate ? rate : 44100; }

    // ── any thread ───────────────────────────────────────────────────────
    void set(const MasterSettings& s);
    void holdFx(uint8_t fx, bool on);
    void releaseFx() { held_.store(0, std::memory_order_relaxed); }
    uint16_t fx() const { return held_.load(std::memory_order_relaxed); }
    /// How far the filters, the crush and the echoes go, 0..100.
    void setAmount(uint8_t a) { amount_.store(a > 100 ? 100 : a, std::memory_order_relaxed); }
    /// The loudest sample out since the last call, 0..1.
    float takePeak() { return peak_.exchange(0.0f, std::memory_order_relaxed); }

    // ── the render ───────────────────────────────────────────────────────
    /// Interleaved stereo in place; @p beat frames a quarter, @p pos frames into the loop.
    void process(float* io, uint32_t frames, uint32_t beat, uint32_t pos);

private:
    static constexpr uint32_t kRing = 1u << 16;   ///< ~1.5 s
    void performance(float* io, uint32_t frames, uint32_t beat, uint32_t pos, uint16_t held);
    void echo(float* io, uint32_t frames, uint32_t beat, uint16_t held);
    void master(float* io, uint32_t frames);

    std::atomic<uint8_t>  knob_[kMasterKnobs] = {};
    std::atomic<bool>     on_{false};
    std::atomic<uint16_t> held_{0};
    std::atomic<uint8_t>  amount_{60};
    std::atomic<float>    peak_{0.0f};
    uint32_t rate_ = 44100;
    // What was just heard, and the echo's line.
    int16_t* past_ = nullptr;
    int16_t* line_ = nullptr;
    uint32_t w_ = 0, lw_ = 0, tail_ = 0;
    uint32_t rung_ = 0;          // frames in the line since it was last silent; what is older is not heard
    uint16_t was_ = 0;
    uint32_t loopAt_ = 0, loopPos_ = 0;       ///< a stutter's or the reverse's end, and where in it
    float    tapeLag_ = 0, tapeSpeed_ = 1;
    float    wet_ = 0, cut_ = 1, gate_ = 1;
    float    svf_[3][2][2] = {};              ///< low pass, high pass, the phone's low pass
    float    crush_[2] = {};
    uint32_t crushLeft_ = 0;
    float    dubLp_[2] = {};
    // The mastering's.
    float    lowLp_[2] = {}, highLp_[2] = {};
    float    env_ = 0, compGain_ = 1, lim_ = 0;
};

} // namespace beatflow
