// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* SPACE, SLICER's reverb: live on the track, not in its sample, so a slice
 * rings on after its end and over the next one. Eight delay lines feeding each
 * other (a feedback network) behind a pre-delay and three diffusers. Turned up
 * it is louder and longer, from a room of 0.7 s to a hall of 4 s. Every slice
 * may send its own amount into it; the room is one, as large as the most of
 * them asks for. */

#include <cstdint>

namespace beatflow {

class Space {
public:
    ~Space();
    /// Before the render runs: 78 kB for its lines; false without room, and then it does nothing.
    bool enable();
    void setRate(uint32_t rate) { rate_ = rate ? rate : 44100; }
    /// The render's: it has something to add, though its track may be silent by now.
    bool active(uint8_t size) const { return mem_ && (size || ringing_); }
    /// How much of a sound goes in with its knob at @p knob, 0..100.
    static float sendOf(uint8_t knob) { return knob ? 0.2f + 0.005f * (float)knob : 0.0f; }
    /// Interleaved stereo; the reverb is added to it. @p size: the room, 0..100
    /// (at 0 it stays what it was); @p send: how much goes in, a frame each.
    void process(float* io, uint32_t frames, uint8_t size, const float* send);

private:
    static constexpr int kLines = 8, kDiffusers = 3;
    static constexpr uint32_t kStep = 64;
    struct Line { float* at = nullptr; uint32_t len = 0, pos = 0; };
    void block(float* io, uint32_t n, const float* send);

    float*   mem_ = nullptr;
    Line     pre_, diff_[kDiffusers], line_[kLines];
    float    low_[kLines] = {}, gain_[kLines] = {}, cut_ = 0;
    int      size_ = -1;
    uint32_t rate_ = 44100, ringing_ = 0;   ///< frames until what is left cannot be heard
    float    in_[kStep], mix_[kLines][kStep];
};

} // namespace beatflow
