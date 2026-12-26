// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/MicClean.hpp"

#include "beatflow/BeatFile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace beatflow {

namespace {

constexpr uint32_t kN = 1024, kHop = kN / 2, kBins = kN / 2 + 1;   // 23 ms windows, half over each other
constexpr uint32_t kPiece = 4096;                                  // frames read at a time: whole hops
constexpr float kRumbleHz = 60.0f;
constexpr float kFloor = 0.14f;            // -17 dB: the room stays, far away; at nothing it would come and go
constexpr float kWhineHz = 1000.0f;        // a whistle (USB's, a charger's) is looked for above this
constexpr float kWhine = 8.0f;             // 9 dB over the bins around it
constexpr uint32_t kAround = 16;           // so many on each side
constexpr float kWhineFloor = 0.01f;       // -40 dB: nobody misses it
constexpr float kOver = 1.6f;              // the noise's peaks are above its mean
constexpr float kQuietGap = 10.0f;         // 20 dB between the quiet and the loud, or there is no quiet
constexpr float kPeakOut = 29200.0f;       // -1 dBFS
constexpr float kMaxGain = 40.0f;          // 32 dB
constexpr float kNoiseTop = 520.0f;         // -36 dBFS
constexpr size_t kLearn = 32, kFew = 4;    // quiet windows the noise is learned from: at most, and enough

/// 24 dB an octave: two biquads of a Butterworth high-pass, on up to two channels.
class Rumble {
public:
    explicit Rumble(float rate) {
        const float w = 2.0f * (float)M_PI * kRumbleHz / rate, cs = std::cos(w), sn = std::sin(w);
        constexpr float q[2] = {0.54119610f, 1.30656296f};
        for (int s = 0; s < 2; ++s) {
            const float al = sn / (2.0f * q[s]), a0 = 1.0f + al;
            b_[s] = (1.0f + cs) / 2.0f / a0;
            a1_[s] = -2.0f * cs / a0;
            a2_[s] = (1.0f - al) / a0;
        }
    }
    float run(int ch, float x) {
        for (int s = 0; s < 2; ++s) {
            float* z = z_[ch][s];
            const float y = b_[s] * x + z[0];
            z[0] = -2.0f * b_[s] * x - a1_[s] * y + z[1];
            z[1] = b_[s] * x - a2_[s] * y;
            x = y;
        }
        return x;
    }

private:
    float b_[2], a1_[2], a2_[2], z_[2][2][2] = {};
};

/// The take as it goes in: the mics as one or as two, without the rumble, [left, right] pairs.
struct Source {
    const WavFile& f;
    bool mono;
    Rumble cut;
    int16_t* raw;
    uint32_t at = 0;

    Source(const WavFile& file, bool oneSound, int16_t* piece) : f(file), mono(oneSound), cut((float)file.rate), raw(piece) {}
    /// The next @p n frames, silence past the end; false when the card failed.
    bool next(float* z, uint32_t n) {
        const uint32_t have = at < f.frames ? std::min(n, f.frames - at) : 0;
        if (have && readFrames(f, readFileAt, at, have, raw) != have) return false;
        for (uint32_t i = 0; i < n; ++i) {
            float l = 0, r = 0;
            if (i < have) {
                l = raw[i * f.channels];
                r = f.channels == 2 ? raw[i * 2 + 1] : 0.0f;
                if (mono && f.channels == 2) l = (l + r) * 0.5f;
            }
            z[2 * i] = cut.run(0, l);
            z[2 * i + 1] = mono ? 0.0f : cut.run(1, r);
        }
        at += n;
        return true;
    }
};

/* Left and right go through one complex transform as its two parts; a gain
 * that is the same for a bin and its mirror is then the same for both. */
float power(const float* z, uint32_t k) {
    const uint32_t m = (kN - k) & (kN - 1);
    return 0.5f * (z[2 * k] * z[2 * k] + z[2 * k + 1] * z[2 * k + 1] + z[2 * m] * z[2 * m] + z[2 * m + 1] * z[2 * m + 1]);
}

static_assert(kBins == MicRoom::kBins);

} // namespace

bool cleanMicTake(const WavFile& in, const char* path, crosspad::IFft& fft, const MicMemory& mem, MicRoom& room, MicCleaned& out,
                  const std::function<void(int)>& progress) {
    out = MicCleaned{};
    if (!in.frames || !in.rate) return false;
    struct Work {
        alignas(16) float z[kN * 2];     // esp-dsp's fast kernel wants it so
        int16_t raw[kPiece * 2];
        float win[kN], hist[kHop * 2], tail[kHop * 2];
        float noise[kBins], gain[kBins], prior[kBins];
        float top[kBins], floor[kBins];       // the most a quiet window had; how far a bin goes down
        MicRoom::Noise own;
    };
    std::unique_ptr<void, void (*)(void*)> hold(mem.alloc(sizeof(Work) + alignof(Work)), mem.free);
    if (!hold) return false;
    Work& w = *reinterpret_cast<Work*>((reinterpret_cast<uintptr_t>(hold.get()) + alignof(Work) - 1) & ~(uintptr_t)(alignof(Work) - 1));
    std::memset(&w, 0, sizeof w);
    for (uint32_t i = 0; i < kN; ++i) w.win[i] = std::sin((float)M_PI * ((float)i + 0.5f) / kN);   // twice: a Hann

    auto say = [&progress, last = -1](uint64_t done, uint64_t of) mutable {
        const int p = (int)(done * 100 / of);
        if (progress && p != last) progress(last = p);
    };
    const uint32_t hops = (in.frames + kHop - 1) / kHop;
    const uint64_t work = (uint64_t)hops * 4;      // the listen is about a quarter of it

    // Are the two mics one sound, and does it hit full scale?
    out.mono = in.channels == 1;
    double mid = 0, both = 0;
    {
        int full = 0;
        for (uint32_t at = 0; at < in.frames; at += kPiece) {
            const uint32_t n = std::min(kPiece, in.frames - at);
            if (readFrames(in, readFileAt, at, n, w.raw) != n) return false;
            for (uint32_t i = 0; i < n; ++i) {
                const float l = w.raw[i * in.channels], r = w.raw[i * in.channels + in.channels - 1];
                mid += (l + r) * (l + r) * 0.25f;
                both += (l * l + r * r) * 0.5f;
                full = std::fabs(l) >= 32600.0f || std::fabs(r) >= 32600.0f ? full + 1 : 0;
                if (full >= 3) out.clipped = true;
            }
        }
        if (in.channels == 2) out.mono = mid >= 0.8 * both;
    }

    // The level of every hop as it will be worked on: the quiet, the loud, the peak.
    std::vector<float> level(hops);
    float peak = 0;
    {
        Source s(in, out.mono, w.raw);
        for (uint32_t h = 0; h < hops; ++h) {
            if (!s.next(w.z, kHop)) return false;
            float e = 0;
            for (uint32_t i = 0; i < kHop * 2; ++i) {
                e += w.z[i] * w.z[i];
                peak = std::max(peak, std::fabs(w.z[i]));
            }
            level[h] = std::sqrt(e / (out.mono ? kHop : kHop * 2));
            say(h, work);
        }
    }
    std::vector<float> sorted(level);
    std::sort(sorted.begin(), sorted.end());
    const float quiet = std::max(sorted[hops / 20], 0.5f), loud = sorted[(size_t)(hops - 1) * 95 / 100];
    // One short hit is a take like any other; what lies under it is noise only when it is as low as noise is.
    const bool hit = sorted[hops - 1] >= quiet * kQuietGap && quiet <= kNoiseTop;
    out.noiseDb = 20.0f * std::log10(quiet / 32768.0f);
    out.gain = std::clamp(kPeakOut / std::max(peak, 1.0f), 0.1f, kMaxGain);

    /* The noise's spectrum: from the quietest windows only, so a room that
     * comes and goes is taken for less than it is, never for more. */
    std::vector<uint32_t> at;
    for (uint32_t h = 1; h + 2 < hops; ++h) at.push_back(h);     // not the very start: the filter settles there
    const auto over = [&level](uint32_t h) { return std::max(level[h], level[h + 1]); };
    std::sort(at.begin(), at.end(), [&over](uint32_t a, uint32_t b) { return over(a) < over(b); });
    size_t use = 0;
    while (use < at.size() && over(at[use]) <= quiet * (use < kFew ? 2.0f : 1.1f)) ++use;
    at.resize(use);
    std::sort(at.begin(), at.end());
    const auto learn = [&](bool mono, MicRoom::Noise& n) {
        std::fill(n.mean, n.mean + kBins, 0.0f);
        std::fill(n.top, n.top + kBins, 0.0f);
        n.known = false;
        int learned = 0;
        for (size_t i = 0; i < at.size(); i += at.size() / kLearn + 1) {
            // Begun one hop early, so the rumble filter has settled.
            Source s(in, mono, w.raw);
            s.at = (at[i] - 1) * kHop;
            if (!s.next(w.z, kHop) || !s.next(w.z, kN)) return false;
            for (uint32_t k = 0; k < kN * 2; ++k) w.z[k] *= w.win[k / 2];
            if (!fft.forward(w.z, kN)) return false;
            for (uint32_t k = 0; k < kBins; ++k) {
                const float p = power(w.z, k);
                n.mean[k] += p;
                n.top[k] = std::max(n.top[k], p);
            }
            ++learned;
        }
        for (float& m : n.mean) m /= (float)std::max(learned, 1);
        n.known = learned >= 3;
        return true;
    };
    MicRoom::Noise& known = out.mono ? room.one : room.two;
    if (!learn(out.mono, w.own)) return false;
    if (w.own.known && (loud >= quiet * kQuietGap || hit)) {
        out.denoised = true;
        known = w.own;
        if (in.channels == 2 && !learn(!out.mono, out.mono ? room.two : room.one)) return false;
    } else if (known.known) {
        /* Its own quietest is sound with the noise in it: the noise is no more than that. */
        out.denoised = out.remembered = true;
        for (uint32_t k = 0; k < kBins; ++k) {
            const float most = w.own.known ? w.own.mean[k] * 2.0f : known.mean[k];
            w.own.mean[k] = std::min(known.mean[k], most);
            w.own.top[k] = std::min(known.top[k], w.own.known ? w.own.top[k] * 2.0f : known.top[k]);
        }
    }
    for (float& f : w.floor) f = kFloor;
    if (out.denoised) {
        std::copy(w.own.mean, w.own.mean + kBins, w.noise);
        std::copy(w.own.top, w.own.top + kBins, w.top);
        /* A whistle: a few bins far above those around them in the quiet
         * windows. It wanders by a bin or two, so its neighbours are held to
         * the most it ever had, and all of it goes. */
        const uint32_t from = std::max((uint32_t)(kWhineHz * kN / (float)in.rate), kAround + 1);
        float around[2 * kAround + 1];
        for (uint32_t k = from; k + kAround < kBins; ++k) {
            std::copy(w.noise + k - kAround, w.noise + k + kAround + 1, around);
            std::nth_element(around, around + kAround, around + 2 * kAround + 1);
            if (w.noise[k] < around[kAround] * kWhine) continue;
            for (uint32_t i = k - 2; i <= k + 2; ++i) w.floor[i] = kWhineFloor;
        }
        for (uint32_t k = from; k + kAround < kBins; ++k) {
            if (w.floor[k] == kFloor) continue;
            w.noise[k] = *std::max_element(w.top + k - 2, w.top + k + 3);
        }
        for (float& n : w.noise) n = n * kOver + 1.0f;
    }

    std::FILE* file = std::fopen(path, "wb");
    if (!file) return false;
    const uint8_t ch = out.mono ? 1 : 2;
    uint8_t head[44];
    wavHeader(head, ch, in.rate, in.frames);
    bool ok = std::fwrite(head, 1, sizeof head, file) == sizeof head;

    Source s(in, out.mono, w.raw);
    int16_t* pcm = w.raw;                 // free again once a hop is read
    for (float& p : w.prior) p = 0.0f;
    /* Window h covers hops h-1 and h; what is done after it is hop h-1. */
    for (uint32_t h = 0; ok && h <= hops; ++h) {
        std::memcpy(w.z, w.hist, sizeof w.hist);
        ok = s.next(w.z + kHop * 2, kHop);
        std::memcpy(w.hist, w.z + kHop * 2, sizeof w.hist);
        if (out.denoised) {
            for (uint32_t k = 0; k < kN * 2; ++k) w.z[k] *= w.win[k / 2];
            ok = ok && fft.forward(w.z, kN);
            /* A Wiener gain whose signal-to-noise leans on the window before
             * (no warbling left behind), but not for what stands out: an
             * attack is let through at once. */
            for (uint32_t k = 0; k < kBins; ++k) {
                const float post = power(w.z, k) / w.noise[k], now = std::max(post - 1.0f, 0.0f);
                const float snr = std::max(0.88f * w.prior[k] + 0.12f * now, now > 6.0f ? 0.7f * now : 0.0f);
                const float g = std::max(snr / (1.0f + snr), w.floor[k]);
                w.prior[k] = g * g * post;
                w.gain[k] = g;
            }
            float before = w.gain[0];
            for (uint32_t k = 0; k < kBins; ++k) {
                const float own = w.gain[k], after = w.gain[std::min(k + 1, kBins - 1)];
                const float g = 0.25f * before + 0.5f * own + 0.25f * after;
                before = own;
                w.z[2 * k] *= g;
                w.z[2 * k + 1] *= g;
                if (k && k < kN / 2) {
                    w.z[2 * (kN - k)] *= g;
                    w.z[2 * (kN - k) + 1] *= g;
                }
            }
            ok = ok && fft.inverse(w.z, kN);
            for (uint32_t k = 0; k < kN * 2; ++k) w.z[k] *= w.win[k / 2];
            for (uint32_t k = 0; k < kHop * 2; ++k) {
                w.z[k] += w.tail[k];
                w.tail[k] = w.z[kHop * 2 + k];
            }
        }
        if (h) {
            const uint32_t n = std::min(kHop, in.frames - (h - 1) * kHop);
            for (uint32_t i = 0; i < n; ++i)
                for (uint8_t c = 0; c < ch; ++c)
                    pcm[i * ch + c] = (int16_t)std::lround(std::clamp(w.z[2 * i + c] * out.gain, -32768.0f, 32767.0f));
            ok = ok && std::fwrite(pcm, ch * 2u, n, file) == n;
        }
        say(hops + (uint64_t)h * 3, work + 3);
    }
    return std::fclose(file) == 0 && ok;
}

} // namespace beatflow
