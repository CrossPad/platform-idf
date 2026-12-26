// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Beat Flow's data: one beat of eight sequences, each four tracks of events
 * (FIRMWARE PROTO/crosspad-beatflow 2/BEATFLOW.md, section 2). Plain data in
 * fixed arrays -- nothing is allocated while it plays. */

#include <cstdint>
#include <cstring>

namespace beatflow {

constexpr uint16_t kPpq        = 96;      ///< ticks a quarter
constexpr uint16_t kTicksBar   = kPpq * 4;
constexpr int      kSeqs       = 8;       ///< A..H
constexpr int      kTracks     = 4;
constexpr int      kMaxEvents  = 512;     ///< a track of a sequence
constexpr int      kPads       = 16;
constexpr uint16_t kStepTicks  = kPpq / 4;   ///< a step of the grid: a sixteenth
constexpr int      kChainMax   = 32;
constexpr uint8_t  kMaxBars    = 8;

/// In the file's order: a beat from before PITCH has the first three.
enum Track : uint8_t { kDrums = 0, kSample = 1, kBass = 2, kPitch = 3 };
/// The tracks played as notes, held as long as the pad is.
constexpr bool isMelodic(uint8_t track) { return track == kBass || track == kPitch; }

/// One hit or note: where in its sequence, which pad (drums, slice) or note
/// (808, pitch), how hard, and for a note how long. 8 bytes, as the spec has it.
struct Event {
    uint16_t tick  = 0;
    uint8_t  id    = 0;
    uint8_t  vel   = 0;
    uint16_t len   = 0;   ///< ticks; 0 for a hit
    uint16_t flags = 0;
};
static_assert(sizeof(Event) == 8, "an event is 8 bytes");

/// A track's events, sorted by tick.
struct EventList {
    uint16_t count = 0;
    Event    ev[kMaxEvents];

    void clear() { count = 0; }
    /// How many stand before @p tick.
    uint16_t before(uint16_t tick) const {
        uint16_t n = 0;
        while (n < count && ev[n].tick < tick) ++n;
        return n;
    }
    /// In tick order, after the events already on its tick. False when full.
    bool insert(const Event& e) {
        if (count >= kMaxEvents) return false;
        uint16_t at = count;
        while (at > 0 && ev[at - 1].tick > e.tick) --at;
        std::memmove(&ev[at + 1], &ev[at], (count - at) * sizeof(Event));
        ev[at] = e;
        ++count;
        return true;
    }
    /// The first event equal to @p e (tick, id, vel, len); true when one went.
    bool removeOne(const Event& e) {
        for (uint16_t i = 0; i < count; ++i) {
            const Event& x = ev[i];
            if (x.tick == e.tick && x.id == e.id && x.vel == e.vel && x.len == e.len) {
                std::memmove(&ev[i], &ev[i + 1], (count - i - 1) * sizeof(Event));
                --count;
                return true;
            }
        }
        return false;
    }
    /// Every event of @p id; how many went.
    uint16_t removeId(uint8_t id) {
        uint16_t w = 0;
        for (uint16_t i = 0; i < count; ++i)
            if (ev[i].id != id) ev[w++] = ev[i];
        const uint16_t gone = count - w;
        count = w;
        return gone;
    }
};

struct Seq {
    char      name[12] = {};
    uint8_t   bars     = 2;          ///< 1, 2, 4 or 8
    bool      used     = false;
    EventList tracks[kTracks];

    static constexpr bool validBars(int b) { return b == 1 || b == 2 || b == 4 || b == kMaxBars; }
    /// Twice as long, the loop's notes in both halves; false at kMaxBars, or
    /// with more notes than a track holds (then nothing has changed).
    bool canDouble() const {
        if (bars * 2 > kMaxBars) return false;
        for (const auto& t : tracks)
            if (t.before((uint16_t)lengthTicks()) * 2 > kMaxEvents) return false;
        return true;
    }
    bool doubleUp() {
        if (!canDouble()) return false;
        const uint16_t len = (uint16_t)lengthTicks();
        for (auto& t : tracks) {
            const uint16_t n = t.before(len);      // what a longer loop left past the end goes
            for (uint16_t i = 0; i < n; ++i) {
                t.ev[n + i] = t.ev[i];
                t.ev[n + i].tick = (uint16_t)(t.ev[i].tick + len);
                t.ev[n + i].flags = 0;
            }
            t.count = (uint16_t)(2 * n);
        }
        bars = (uint8_t)(bars * 2);
        return true;
    }
    uint32_t lengthTicks() const { return (uint32_t)bars * kTicksBar; }
    bool empty() const {
        for (const auto& t : tracks)
            if (t.count) return false;
        return true;
    }
};

/// A track of a sequence rendered to audio (MIX: FREEZE): one loop of
/// interleaved stereo at unity, played in place of the track's events while
/// the loop is as long as when it was rendered. Any edit of that track thaws it.
struct FrozenAudio {
    const int16_t* pcm = nullptr;
    uint32_t frames = 0;   ///< one loop, as the engine counts it
    uint8_t  seq = 0, track = 0;
};

/// A drum pad's own place in the mix (MIX → PADS), over what its kit says.
struct PadMix {
    uint8_t level = 100;   ///< percent, 0..150
    int8_t  pan   = 0;     ///< -50..50
    int8_t  semis = 0;     ///< -12..12
    bool operator==(const PadMix& o) const { return level == o.level && pan == o.pan && semis == o.semis; }
};
constexpr uint8_t kPadLevelMax = 150;

/// What EDIT changes of a pad's sound; the file it comes from stays as
/// it is. What is not set is the kit's. Frames are the source file's.
struct PadEdit {
    uint32_t start = 0, end = 0;   ///< with trim; end 0: to the file's end
    uint16_t hp = 0, lp = 0;       ///< Hz with fx, 0: off
    bool     trim = false, fx = false;
    bool     reverse = false;      ///< with fx
    bool     norm = false;         ///< its peak brought to -0.3 dBFS
    int8_t   choke = -1;           ///< 0..7, -1: the kit's
    bool any() const { return trim || fx || norm || choke >= 0; }
    bool operator==(const PadEdit& o) const {
        return start == o.start && end == o.end && hp == o.hp && lp == o.lp && trim == o.trim && fx == o.fx &&
               reverse == o.reverse && norm == o.norm && choke == o.choke;
    }
};

/// SLICER's FX: what the sample, or one slice of it, is rendered through (SampleTone.hpp).
enum ToneKnob : uint8_t { kToneDrive = 0, kTonePunch, kToneCrush, kToneLofi, kToneLow, kToneHigh, kToneSpace, kTonePitch,
                          kToneChorus, kToneFlanger, kTonePhaser, kToneTremolo, kToneKnobs };
struct Tone {
    int8_t v[kToneKnobs] = {};
    /// What the sample itself is rendered through: SPACE plays live, on the track.
    Tone rendered() const {
        Tone t = *this;
        t.v[kToneSpace] = 0;
        return t;
    }
    bool any() const {
        for (int8_t x : v) if (x) return true;
        return false;
    }
    bool operator==(const Tone& o) const { return !std::memcmp(v, o.v, sizeof v); }
};

/// The slices with FX of their own: made from the original, in place of the
/// sample's. One with a tone of nothing is the original, whatever the others have.
struct SliceTones {
    Tone     tone[kPads];
    uint16_t own = 0;              ///< a bit each
    bool has(int i) const { return own >> i & 1; }
    const Tone& of(int i, const Tone& all) const { return has(i) ? tone[i] : all; }
    void set(int i, const Tone& t, const Tone& all) {
        const bool other = !(t == all);
        own = (uint16_t)((own & ~(1u << i)) | (unsigned)other << i);
        tone[i] = other ? t : Tone{};
    }
};

/// The same of a slice, frames counted from its cut; its place in the mix goes
/// with it, as slices have no page of their own there.
struct SliceEdit {
    PadEdit edit;
    PadMix  mix;
    bool any() const { return edit.any() || mix.level != 100 || mix.pan || mix.semis; }
};

/// A track's equalizer (MIX: EQ), whole dB a band, 0 is nothing.
enum EqBand : uint8_t { kEqLow = 0, kEqMid, kEqHigh, kEqBands };
constexpr int kEqMax = 12;

/// How a sequence sounds: each has its own of it, over the kit, the sample and
/// its cuts, which are the beat's. A new sequence begins with that of the one
/// it is made from.
struct SeqSound {
    int8_t     eq[kTracks][kEqBands] = {};   ///< dB
    PadMix     pads[kPads];
    PadEdit    edit[kPads];
    SliceEdit  slice[kPads];
    Tone       tone;                         ///< the sample's FX
    SliceTones sliceTones;
};

struct ChainStep {
    uint8_t seq     = 0;
    uint8_t repeats = 1;
};

/// The grid a recorded hit lands on: off, an eighth, a sixteenth, a sixteenth
/// triplet -- in ticks.
enum class Quant : uint8_t { Off = 0, Eighth, Sixteenth, SixteenthT };
inline uint16_t quantTicks(Quant q) {
    switch (q) {
        case Quant::Eighth:     return kPpq / 2;
        case Quant::Sixteenth:  return kPpq / 4;
        case Quant::SixteenthT: return kPpq / 6;
        default:                return 0;
    }
}

enum class Scale : uint8_t { Minor = 0, Major, Dorian, MinorPenta, Count };

/// The sixteen notes the pads play in @p scale from @p root (MIDI note of
/// pad 1): pad 1 the root, each pad the next step up the scale.
inline uint8_t scaleNote(Scale scale, uint8_t root, uint8_t pad) {
    static const uint8_t kSteps[][7] = {
        {0, 2, 3, 5, 7, 8, 10},    // natural minor
        {0, 2, 4, 5, 7, 9, 11},    // major
        {0, 2, 3, 5, 7, 9, 10},    // dorian
        {0, 3, 5, 7, 10, 0, 0},    // minor pentatonic (5 steps)
    };
    const uint8_t n = scale == Scale::MinorPenta ? 5 : 7;
    const uint8_t s = (uint8_t)scale < (uint8_t)Scale::Count ? (uint8_t)scale : 0;
    const int note = root + 12 * (pad / n) + kSteps[s][pad % n];
    return (uint8_t)(note < 0 ? 0 : note > 127 ? 127 : note);
}

/// A pad's note sits on the scale's root (shown brighter).
inline bool scaleIsRoot(Scale scale, uint8_t pad) {
    const uint8_t n = scale == Scale::MinorPenta ? 5 : 7;
    return pad % n == 0;
}

} // namespace beatflow
