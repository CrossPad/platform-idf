// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/SampleTone.hpp"

#include "beatflow/BeatFile.hpp"
#include "beatflow/Chop.hpp"
#include "beatflow/TrackEq.hpp"

#include <crosspad/dsp/TimeStretch.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

namespace beatflow {

namespace {

constexpr uint32_t kPiece = 512;       // frames through the knobs at once: they stay in the cache
constexpr uint32_t kAhead = 65536;     // bytes read from the card at once, and written
constexpr uint32_t kSay = 8192;        // frames between two steps

/// tanh, near enough, and level from 3 on.
inline float squash(float x) {
    x = std::clamp(x, -3.0f, 3.0f);
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}
float onePole(float ms, uint32_t rate) { return 1.0f - std::exp(-1000.0f / (ms * (float)rate)); }

/// A sine, near enough, of @p p turns (0..1).
inline float wave(float p) {
    const float x = 2.0f * p - 1.0f;
    return -4.0f * x * (1.0f - std::fabs(x));
}
/// A slow turn, where it stands at a frame of the sample: a slice alone moves as it does in the whole.
struct Lfo {
    float at = 0, step = 0;
    void set(float hz, uint32_t frame, uint32_t rate) {
        step = hz / (float)rate;
        const double t = (double)frame * hz / rate;
        at = (float)(t - std::floor(t));
    }
    void next() { if ((at += step) >= 1.0f) at -= 1.0f; }
    float turned(float by) const { const float p = at + by; return wave(p >= 1.0f ? p - 1.0f : p); }
};

/// CHORUS, FLANGER, PHASER, TREMOLO: what moves, a side a little after the other.
class Moving {
public:
    static constexpr uint32_t kChorus = 2048, kFlanger = 512;      // frames of the lines, a power of two
    static constexpr uint32_t kFloats = 2 * (kChorus + kFlanger);

    Moving(const Tone& t, uint32_t rate) : rate_(rate) {
        chorus_ = (float)t.v[kToneChorus] / 100.0f;
        flanger_ = (float)t.v[kToneFlanger] / 100.0f;
        phaser_ = (float)t.v[kTonePhaser] / 100.0f;
        tremolo_ = (float)t.v[kToneTremolo] / 100.0f;
    }
    bool any() const { return phaser_ > 0 || tremolo_ > 0 || lines(); }
    bool lines() const { return chorus_ > 0 || flanger_ > 0; }
    void give(float* mem) {
        std::fill(mem, mem + kFloats, 0.0f);
        c_ = mem;
        f_ = mem + 2 * kChorus;
    }
    void from(uint32_t frame) {
        cl_.set(0.9f, frame, rate_);
        fl_.set(0.35f, frame, rate_);
        pl_.set(0.6f, frame, rate_);
        tl_.set(4.5f, frame, rate_);
    }
    void process(float* io, uint32_t n) {
        float* const end = io + 2 * (size_t)n;
        const float ms = (float)rate_ / 1000.0f;
        if (phaser_ > 0) {                 // six all-passes swept from 250 Hz to 3.5 kHz, their notches with them
            const float back = 0.6f * phaser_, norm = 1.0f / (1.0f + 0.4f * phaser_);
            for (float* x = io; x < end; x += 2, pl_.next())
                for (int c = 0; c < 2; ++c) {
                    if ((sweep_[c]++ & 15) == 0) {
                        const float hz = 935.0f * std::exp2(1.9f * pl_.turned(c ? 0.25f : 0.0f)), w = std::min(1.4f, 3.14159265f * hz / (float)rate_);
                        const float t = std::tan(w);
                        a_[c] = (t - 1.0f) / (t + 1.0f);
                    }
                    const float a = a_[c];
                    float y = x[c] + back * last_[c];
                    for (float& z : ap_[c]) {
                        const float o = a * y + z;
                        z = y - a * o;
                        y = o;
                    }
                    last_[c] = y;
                    x[c] = (x[c] + phaser_ * y) * norm;
                }
        }
        if (flanger_ > 0) {                // a copy 0.4 to 5 ms behind, fed back
            const float back = 0.75f * flanger_, norm = 1.0f / (1.0f + 0.7f * flanger_);
            for (float* x = io; x < end; x += 2, fl_.next(), ++fw_)
                for (int c = 0; c < 2; ++c) {
                    const float up = 0.5f + 0.5f * fl_.turned(c ? 0.25f : 0.0f);
                    const float y = tap(f_, kFlanger, c, fw_, (0.4f + 4.6f * up * up) * ms);
                    f_[2 * (fw_ & (kFlanger - 1)) + c] = x[c] + back * y;
                    x[c] = (x[c] + flanger_ * y) * norm;
                }
        }
        if (chorus_ > 0) {                 // two more voices, never quite in tune
            const float deep = (1.5f + 3.5f * chorus_) * ms, norm = 1.0f / (1.0f + 0.6f * chorus_);
            for (float* x = io; x < end; x += 2, cl_.next(), ++cw_)
                for (int c = 0; c < 2; ++c) {
                    c_[2 * (cw_ & (kChorus - 1)) + c] = x[c];
                    const float y = tap(c_, kChorus, c, cw_, 11.0f * ms + deep * cl_.turned(c ? 0.5f : 0.0f))
                                  + tap(c_, kChorus, c, cw_, 19.0f * ms + deep * cl_.turned(c ? 0.75f : 0.25f));
                    x[c] = (x[c] + 0.85f * chorus_ * y) * norm;
                }
        }
        if (tremolo_ > 0)
            for (float* x = io; x < end; x += 2, tl_.next())
                for (int c = 0; c < 2; ++c) x[c] *= 1.0f - 0.95f * tremolo_ * (0.5f - 0.5f * tl_.turned(c ? 0.25f : 0.0f));
    }

private:
    static float tap(const float* line, uint32_t size, int c, uint32_t w, float behind) {
        const uint32_t whole = (uint32_t)behind;
        const float part = behind - (float)whole;
        const float a = line[2 * ((w - whole) & (size - 1)) + c], b = line[2 * ((w - whole - 1) & (size - 1)) + c];
        return a + (b - a) * part;
    }
    uint32_t rate_, cw_ = 0, fw_ = 0, sweep_[2] = {};
    float    chorus_ = 0, flanger_ = 0, phaser_ = 0, tremolo_ = 0;
    float   *c_ = nullptr, *f_ = nullptr;
    Lfo      cl_, fl_, pl_, tl_;
    float    a_[2] = {}, ap_[2][6] = {}, last_[2] = {};
};

/// The knobs in the order a sound goes through them; PITCH comes before them, SPACE is not rendered (Space).
class Chain {
public:
    Chain(const Tone& t, uint32_t rate) : moving(t, rate) {
        punch_ = (float)t.v[kTonePunch] / 100.0f * 2.2f;
        fast_ = onePole(1.0f, rate);
        slow_ = onePole(20.0f, rate);
        fall_ = onePole(80.0f, rate);
        const float d = (float)t.v[kToneDrive] / 100.0f;
        drive_ = d > 0 ? 1.0f + 14.0f * d * d + 1.5f * d : 0.0f;
        makeup_ = d > 0 ? (1.0f - 0.3f * d) / squash(std::min(drive_, 3.0f)) : 1.0f;
        const float lo = (float)t.v[kToneLofi] / 100.0f;
        hold_ = lo > 0 ? std::min(1.0f, 26000.0f * std::pow(0.13f, lo) / (float)rate) : 0.0f;
        const float c = (float)t.v[kToneCrush] / 100.0f;
        levels_ = c > 0 ? std::exp2(14.0f - 11.0f * c) : 0.0f;
        db_[kEqLow] = t.v[kToneLow];
        db_[kEqHigh] = t.v[kToneHigh];
        eq_.set(db_, rate);
    }

    void process(float* io, uint32_t n) {
        float* const end = io + 2 * (size_t)n;
        if (punch_ != 0) {                 // the attack is where the quick follower is ahead of the slow one
            float quick = quick_, late = late_;
            const float turn = punch_ * (punch_ > 0 ? 1.0f : 0.41f);
            for (float* x = io; x < end; x += 2) {
                const float a = std::max(std::fabs(x[0]), std::fabs(x[1]));
                quick += (a - quick) * (a > quick ? fast_ : fall_);
                late += (a - late) * (a > late ? slow_ : fall_);
                if (quick <= late) continue;
                const float g = std::max(0.1f, 1.0f + turn * (quick - late) / (quick + 1e-4f));
                x[0] *= g;
                x[1] *= g;
            }
            quick_ = quick;
            late_ = late;
        }
        if (drive_ > 0)
            for (float* x = io; x < end; ++x) *x = squash(*x * drive_) * makeup_;
        if (hold_ > 0)                     // a slower converter: each value held, the steps left in
            for (float* x = io; x < end; x += 2) {
                phase_ += hold_;
                if (phase_ >= 1.0f) {
                    phase_ -= 1.0f;
                    held_[0] = x[0];
                    held_[1] = x[1];
                }
                x[0] = held_[0];
                x[1] = held_[1];
            }
        if (levels_ > 0) {
            const float one = 1.0f / levels_;
            for (float* x = io; x < end; ++x) *x = (float)(int32_t)(*x * levels_ + (*x < 0 ? -0.5f : 0.5f)) * one;
        }
        if (eq_.active()) eq_.process(io, n);
        if (moving.any()) moving.process(io, n);
    }

    Moving moving;

private:
    float punch_ = 0, fast_ = 0, slow_ = 0, fall_ = 0, quick_ = 0, late_ = 0;
    float drive_ = 0, makeup_ = 1, hold_ = 0, phase_ = 1.0f, held_[2] = {}, levels_ = 0;
    int8_t  db_[kEqBands] = {};
    TrackEq eq_;
};

/// Past 0.8 the peaks bend, the harder the further, and never reach the top: nothing is cut flat.
inline int16_t bent(float x) {
    const float over = std::fabs(x) - 0.8f;
    if (over > 0) x = std::copysign(0.8f + 0.2f * over / (over + 0.2f), x);
    return (int16_t)(x * 32767.0f);
}

/// Where a render goes: a file, in whole blocks of it, or memory.
class Out {
public:
    ~Out() { if (f_) std::fclose(f_); }
    /// @p mem: kAhead bytes to gather in.
    bool toFile(const char* path, uint8_t* mem) {
        f_ = std::fopen(path, "wb");
        if (f_) std::setvbuf(f_, nullptr, _IONBF, 0);
        to_ = mem;
        size_ = kAhead;
        return f_ != nullptr;
    }
    void toMemory(uint8_t* mem, uint32_t bytes) { to_ = mem; size_ = bytes; }
    bool put(const void* src, uint32_t bytes) {
        const uint8_t* p = static_cast<const uint8_t*>(src);
        while (bytes) {
            const uint32_t k = std::min(bytes, size_ - at_);
            if (!k) return false;
            std::memcpy(to_ + at_, p, k);
            at_ += k;
            p += k;
            bytes -= k;
            if (f_ && at_ == size_ && !flush()) return false;
        }
        return true;
    }
    bool close() {
        if (!f_) return at_ == size_;
        const bool ok = flush();
        std::FILE* f = f_;
        f_ = nullptr;
        return std::fclose(f) == 0 && ok;
    }

private:
    bool flush() {
        const bool ok = std::fwrite(to_, 1, at_, f_) == at_;
        at_ = 0;
        return ok;
    }
    std::FILE* f_ = nullptr;
    uint8_t* to_ = nullptr;
    uint32_t size_ = 0, at_ = 0;
};

/// Everything a render goes through, in one place on the heap.
struct Job {
    Job(const Tone& t, uint32_t rate) : chain(t, rate) {}

    Chain chain;
    WavFile in;
    uint8_t channels = 2;                               // of what is made
    ToneSource near;                                    // frames of it already in memory
    int16_t* ahead = nullptr;                           // kAhead bytes of the card, from aheadAt on
    uint32_t aheadAt = 0, aheadFrames = 0;
    uint32_t first = 0, lead = 0, body = 0, done = 0;   // done: frames out, the lead's too
    Out out;
    Peaks* peaks = nullptr;
    bool (*step)(void*, uint8_t) = nullptr;
    void* ctx = nullptr;
    uint32_t saidAt = 0;
    bool plain = false;                                 // nothing turned: the sample itself
    // PITCH: the stretched sound read faster or slower, its last three frames and where the next one is, 32.32.
    uint64_t pos = 0, stride = 0;
    uint32_t heard = 0, made = 0, gathered = 0;
    int16_t  tail[3 * 2] = {};
    int16_t  piece[kPiece * 2];
    float    f[kPiece * 2];
    int16_t  s[kPiece * 2];

    uint32_t total() const { return lead + body; }
    /// Frames of the file from @p at on that are in memory, and how many.
    const int16_t* here(uint32_t at, uint32_t& n) {
        if (at >= near.first && at < near.first + near.frames) {
            n = near.first + near.frames - at;
            return near.pcm + (size_t)(at - near.first) * in.channels;
        }
        if (!ahead) return nullptr;
        if (at < aheadAt || at >= aheadAt + aheadFrames) {
            const uint32_t end = first + total();
            aheadAt = at;
            aheadFrames = readFrames(in, readFileAt, at, std::min(kAhead / (in.channels * 2u), end - at), ahead);
            if (!aheadFrames) return nullptr;
        }
        n = aheadAt + aheadFrames - at;
        return ahead + (size_t)(at - aheadAt) * in.channels;
    }
    /// Stereo frames of the input, silence past its end.
    bool read(uint32_t at, int16_t* dst, uint32_t n) {
        uint32_t have = at < total() ? std::min(n, total() - at) : 0;
        n -= have;
        for (at += first; have;) {
            uint32_t k = 0;
            const int16_t* p = here(at, k);
            if (!p) return false;
            k = std::min(k, have);
            if (in.channels == 2) std::memcpy(dst, p, (size_t)k * 4);
            else
                for (uint32_t i = 0; i < k; ++i) dst[2 * i] = dst[2 * i + 1] = p[i];
            dst += 2 * (size_t)k;
            at += k;
            have -= k;
        }
        std::fill(dst, dst + 2 * (size_t)n, (int16_t)0);
        return true;
    }
    /// At most kPiece stereo frames out, through the chain; the lead is heard by it and not written.
    bool write(const int16_t* src, uint32_t n) {
        int16_t* d = s;
        if (plain) std::copy(src, src + 2 * (size_t)n, s);
        else {
            for (uint32_t i = 0; i < 2 * n; ++i) f[i] = (float)src[i] * (1.0f / 32768.0f);
            chain.process(f, n);
            for (uint32_t i = 0; i < 2 * n; ++i) s[i] = bent(f[i]);
        }
        const uint32_t skip = done >= lead ? 0 : std::min(n, lead - done), keep = n - skip;
        d += 2 * (size_t)skip;
        if (channels == 1)
            for (uint32_t i = 0; i < keep; ++i) d[i] = d[2 * i];
        done += n;
        if (!keep) return true;
        if (peaks) peaks->add(d, keep, channels);
        return out.put(d, keep * channels * 2u);
    }
    bool said(uint32_t at, uint32_t of) {
        if (!step || (at < of && at - saidAt < kSay)) return true;
        saidAt = at;
        return step(ctx, (uint8_t)((uint64_t)at * 100 / std::max<uint32_t>(of, 1)));
    }
    bool header() {
        uint8_t h[44];
        wavHeader(h, channels, in.rate, body);
        return out.put(h, sizeof h);
    }

    bool straight() {
        for (uint32_t at = 0; at < total(); at += kPiece) {
            const uint32_t n = std::min(kPiece, total() - at);
            if (!read(at, piece, n) || !write(piece, n) || !said(at + n, total())) return false;
        }
        return true;
    }

    /// The next @p n stretched frames, cubic between them as the pads pitch a sample (core's TimeStretch::repitch).
    bool faster(const int16_t* src, uint32_t n) {
        auto at = [&](int64_t k) { return k < (int64_t)heard ? tail + 2 * (k - (int64_t)heard + 3) : src + 2 * (k - (int64_t)heard); };
        for (; made < total(); pos += stride) {
            const int64_t k = (int64_t)(pos >> 32);
            if (k + 2 >= (int64_t)(heard + n)) break;
            const float x = (float)(uint32_t)pos * (1.0f / 4294967296.0f);
            const int16_t *a, *b, *c, *d;
            if (k > (int64_t)heard) {
                a = src + 2 * (k - 1 - (int64_t)heard);
                b = a + 2;
                c = a + 4;
                d = a + 6;
            } else {
                a = at(k - 1);
                b = at(k);
                c = at(k + 1);
                d = at(k + 2);
            }
            for (int ch = 0; ch < 2; ++ch) {
                const float y0 = a[ch], y1 = b[ch], y2 = c[ch], y3 = d[ch];
                const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                piece[2 * gathered + ch] = (int16_t)std::clamp(((c3 * x + c2) * x + c1) * x + y1, -32768.0f, 32767.0f);
            }
            ++made;
            if (++gathered == kPiece || made == total()) {
                const uint32_t g = gathered;
                gathered = 0;
                if (!write(piece, g)) return false;
            }
        }
        int16_t last[6];
        for (int i = 0; i < 3; ++i) std::copy(at((int64_t)(heard + n) - 3 + i), at((int64_t)(heard + n) - 3 + i) + 2, last + 2 * i);
        std::copy(last, last + 6, tail);
        heard += n;
        return true;
    }
    /// Stretched, and read faster or slower as it comes: one pass, nothing in between on the card.
    bool pitched(int semis, void* work) {
        using crosspad::TimeStretch;
        const uint32_t n = total();
        const double r = std::clamp(std::pow(2.0, semis / 12.0), (double)TimeStretch::kMinRatio, (double)TimeStretch::kMaxRatio);
        const uint32_t longer = std::clamp<uint32_t>((uint32_t)((double)n * r), (n + 1) / 2, n * 2);   // within the ratio's own limits
        stride = ((uint64_t)longer << 32) / n;
        if (!TimeStretch::run(n, longer, work,
                [](void* c, uint32_t at, int16_t* dst, uint32_t k) { return static_cast<Job*>(c)->read(at, dst, k); },
                [](void* c, const int16_t* src, uint32_t k) { return static_cast<Job*>(c)->faster(src, k); },
                [](void* c, uint32_t at, uint32_t of) { return static_cast<Job*>(c)->said(at, of); }, this)) return false;
        static constexpr int16_t kSilence[8 * 2] = {};
        while (made < n)
            if (!faster(kSilence, 8)) return false;
        return true;
    }
};

} // namespace

namespace {

/// What sets a render up and calls the loops (Job's): cold, as only they need the speed.
[[gnu::cold]] bool render(const WavFile& f, uint32_t start, uint32_t end, uint32_t lead, const Tone& tone, const char* path, void** to, const ToneSource& near,
            const Allocator& mem, bool (*step)(void*, uint8_t), void* ctx, Peaks* peaks, std::string* why) {
    using Hold = std::unique_ptr<void, void (*)(void*)>;
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    end = std::min(end, f.frames);
    if (start >= end) return fail("nothing to change");
    // The small ones first: what is worked on most gets the quickest memory there is.
    Hold work(tone.v[kTonePitch] ? mem.alloc(crosspad::TimeStretch::workBytes()) : nullptr, mem.free);
    Hold hold(mem.alloc(sizeof(Job)), mem.free);
    if (!hold || (tone.v[kTonePitch] && !work)) return fail("not enough memory");
    std::unique_ptr<Job, void (*)(Job*)> j(new (hold.get()) Job(tone, f.rate), [](Job* p) { p->~Job(); });
    Moving& moving = j->chain.moving;
    Hold lines(moving.lines() ? mem.alloc(Moving::kFloats * sizeof(float)) : nullptr, mem.free);
    if (moving.lines()) {
        if (!lines) return fail("not enough memory");
        moving.give(static_cast<float*>(lines.get()));
    }
    j->channels = (uint8_t)toneChannels(f, tone);
    j->in = f;
    j->near = near;
    j->lead = std::min(lead, start) / kPiece * kPiece;   // whole pieces: the peaks count in them
    j->first = start - j->lead;
    j->body = end - start;
    moving.from(j->first);
    const bool held = near.pcm && near.first <= j->first && near.first + near.frames >= end;
    Hold ahead(held ? nullptr : mem.alloc(kAhead), mem.free);
    Hold gather(path ? mem.alloc(kAhead) : nullptr, mem.free);
    const uint32_t bytes = 44 + j->body * j->channels * 2;
    Hold sound(path ? nullptr : mem.alloc(bytes), mem.free);
    if ((!held && !ahead) || !(path ? gather : sound)) return fail("not enough memory");
    j->ahead = static_cast<int16_t*>(ahead.get());
    j->plain = !tone.rendered().any();
    j->peaks = peaks;
    j->step = step;
    j->ctx = ctx;
    if (peaks) peaks->begin(j->body, f.rate, 256);
    if (!path) j->out.toMemory(static_cast<uint8_t*>(sound.get()), bytes);
    else if (!j->out.toFile(path, static_cast<uint8_t*>(gather.get()))) return fail("could not write, is the card full?");
    bool ok = j->header() && (work ? j->pitched(tone.v[kTonePitch], work.get()) : j->straight());
    ok = j->out.close() && ok;
    if (!ok) return fail("could not write, is the card full?");
    if (to) *to = sound.release();
    return true;
}

} // namespace

uint8_t toneChannels(const WavFile& f, const Tone& t) {
    return t.v[kToneChorus] || t.v[kToneFlanger] || t.v[kTonePhaser] || t.v[kToneTremolo] ? 2 : f.channels;
}

bool renderTone(const WavFile& f, uint32_t start, uint32_t end, uint32_t lead, const Tone& tone, const char* path, const Allocator& mem,
                bool (*step)(void* ctx, uint8_t percent), void* ctx, Peaks* peaks, std::string* why) {
    return render(f, start, end, lead, tone, path, nullptr, ToneSource{}, mem, step, ctx, peaks, why);
}

void* renderToneToMemory(const WavFile& f, uint32_t start, uint32_t end, uint32_t lead, const Tone& tone, const ToneSource& near, const Allocator& mem,
                         bool (*step)(void* ctx, uint8_t percent), void* ctx, uint32_t& bytes, std::string* why) {
    void* wav = nullptr;
    if (!render(f, start, end, lead, tone, nullptr, &wav, near, mem, step, ctx, nullptr, why)) return nullptr;
    bytes = 44 + (std::min(end, f.frames) - start) * toneChannels(f, tone) * 2;
    return wav;
}

} // namespace beatflow
