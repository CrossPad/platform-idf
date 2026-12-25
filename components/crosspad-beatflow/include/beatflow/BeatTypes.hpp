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
constexpr int      kChainMax   = 32;
constexpr uint8_t  kMaxBars    = 4;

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
    uint8_t   bars     = 2;          ///< 1, 2 or 4
    bool      used     = false;
    EventList tracks[kTracks];

    uint32_t lengthTicks() const { return (uint32_t)bars * kTicksBar; }
    bool empty() const {
        for (const auto& t : tracks)
            if (t.count) return false;
        return true;
    }
};

/// A track of a sequence rendered to audio (MIX: ZAMROŹ): one loop of
/// interleaved stereo at unity, played in place of the track's events while
/// the loop is as long as when it was rendered. Any edit of that track thaws it.
struct FrozenAudio {
    const int16_t* pcm = nullptr;
    uint32_t frames = 0;   ///< one loop, as the engine counts it
    uint8_t  seq = 0, track = 0;
};

/// A drum pad's own place in the mix (MIX → PADY), over what its kit says.
struct PadMix {
    uint8_t level = 100;   ///< percent, 0..150
    int8_t  pan   = 0;     ///< -50..50
    int8_t  semis = 0;     ///< -12..12
};
constexpr uint8_t kPadLevelMax = 150;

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
