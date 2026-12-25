// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/CardSound.hpp"

#include <algorithm>
#include <cmath>

namespace beatflow {

namespace {
constexpr float kAttackFrames = 32.0f;     // ~0.7 ms: a hit starts without a click
constexpr float kCutFrames    = 220.0f;    // ~5 ms: a choke or a steal fades out
constexpr uint64_t kOne       = 1ull << 32;

bool holds(const SoundSet* set, const int16_t* data) {
    if (!set) return false;
    for (const Sound& s : set->pad)
        if (s.buf && s.buf->data == data) return true;
    return false;
}
} // namespace

RamSampler::RamSampler() {
    for (uint8_t p = 0; p < SoundSet::kSounds; ++p) setPadMix(p, PadMix{});
}

void RamSampler::setPadMix(uint8_t pad, const PadMix& m) {
    if (pad >= SoundSet::kSounds) return;
    padLevel_[pad].store(std::min(m.level, kPadLevelMax), std::memory_order_relaxed);
    padPan_[pad].store(m.pan, std::memory_order_relaxed);
    padSemis_[pad].store(m.semis, std::memory_order_relaxed);
}

void RamSampler::publish(uint8_t track, const SoundSet* set) {
    if (track < kTracks) want_[track].store(set, std::memory_order_release);
}

/* A track whose set changed loses at once the voices whose buffers the new
 * set does not have: the loader is about to free them. */
void RamSampler::takeSets() {
    for (uint8_t t = 0; t < kTracks; ++t) {
        const SoundSet* w = want_[t].load(std::memory_order_acquire);
        if (w == set_[t]) continue;
        for (auto& v : voices_)
            if (v.on && v.track == t && !holds(w, v.data)) stop(v);
        set_[t] = w;
        acked_[t].store(w, std::memory_order_release);
    }
}

void RamSampler::stop(Voice& v) {
    v.on = false;
    if (v.stream < 0) return;
    Stream& st = streams_[v.stream];
    st.ended.store(st.started.load(std::memory_order_relaxed), std::memory_order_release);
    v.stream = -1;
}

int8_t RamSampler::claimStream(const SampleBuf& b, uint32_t end) {
    if (!pool_ || !read_) return -1;
    for (int i = 0; i < kStreams; ++i) {
        Stream& st = streams_[i];
        const uint32_t n = st.started.load(std::memory_order_relaxed);
        if (st.closed.load(std::memory_order_acquire) != n) continue;
        st.file = *b.file;
        st.from = b.heldEnd() - 1;     // the head's last frame again: a step across the seam finds both its ends
        st.end = end;
        st.play.store(b.at, std::memory_order_relaxed);
        st.started.store(n + 1, std::memory_order_release);
        return (int8_t)i;
    }
    return -1;
}

bool RamSampler::serviceStreams() {
    if (!pool_ || !read_) return false;
    bool busy = false;
    for (Stream& st : streams_) {
        const uint32_t n = st.started.load(std::memory_order_acquire);
        if (n == st.closed.load(std::memory_order_relaxed)) continue;
        if (st.ended.load(std::memory_order_acquire) == n) {
            if (st.ring.isOpen()) st.ring.close(*pool_);
            st.closed.store(n, std::memory_order_release);
            continue;
        }
        if (!st.ring.isOpen() && !st.ring.open(*pool_, st.file.path, st.file.channels, st.from, st.end, kRingBlocks)) continue;
        WavSource src(st.file, read_);
        busy |= st.ring.service(src, st.play.load(std::memory_order_relaxed), 3) > 0;
    }
    return busy;
}

void RamSampler::closeStreams() {
    stopAll();
    serviceStreams();
}

RamSampler::Voice* RamSampler::claim() {
    Voice* oldest = nullptr;
    for (auto& v : voices_) {
        if (!v.on) return &v;
        if (!oldest || v.age < oldest->age) oldest = &v;
    }
    return oldest;
}

void RamSampler::trigger(uint8_t track, uint8_t id, uint8_t vel, uint32_t offset) {
    takeSets();
    if (track >= kTracks || !set_[track]) return;
    const SoundSet& set = *set_[track];
    const Sound* s = nullptr;
    float semis = 0.0f;
    if (set.pitched) {
        /* The zone whose note is nearest: the least stretched. */
        float best = 1e9f;
        for (const Sound& z : set.pad) {
            if (!z.buf || !z.buf->data) continue;
            const float d = std::fabs((float)id - z.root);
            if (d < best) { best = d; s = &z; }
        }
        if (!s) return;
        semis = (float)id - s->root;
        /* A note held again is cut and played anew, as a played bass is. */
        for (auto& v : voices_)
            if (v.on && v.track == track && v.id == id && v.fadeStep == 0.0f) v.fadeStep = 1.0f / kCutFrames;
    } else {
        if (id > SoundSet::kWhole) return;
        s = id == SoundSet::kWhole ? &set.whole : &set.pad[id];
    }
    if (!s->buf || !s->buf->data || !s->buf->frames) return;
    uint32_t end = s->end && s->end <= s->buf->frames ? s->end : s->buf->frames;
    const uint32_t held = s->buf->heldEnd();
    if (s->start >= end || s->start < s->buf->at || s->start + 1 >= held) return;
    if (s->choke) {
        for (auto& v : voices_)
            if (v.on && v.track == track && v.choke == s->choke && v.fadeStep == 0.0f) v.fadeStep = 1.0f / kCutFrames;
    }
    Voice* v = claim();
    stop(*v);   // stolen: cut where it is, not faded -- its slot is wanted now
    if (end > held) {
        v->stream = claimStream(*s->buf, end);
        if (v->stream < 0) end = held;   // no ring left: as much as is in memory
    }
    float g = s->gain * (float)vel / 127.0f / 32768.0f, pan = s->pan;
    if (track == kDrums) {
        g *= (float)padLevel_[id].load(std::memory_order_relaxed) / 100.0f;
        pan += (float)padPan_[id].load(std::memory_order_relaxed) / 50.0f;
        semis = (float)padSemis_[id].load(std::memory_order_relaxed);
    }
    pan = std::clamp(pan, -1.0f, 1.0f);
    double ratio = (double)(s->ratio > 0.0f ? s->ratio : 1.0f) * (double)s->buf->rate / (double)outRate_;
    if (semis != 0.0f) ratio *= std::pow(2.0, (double)semis / 12.0);
    v->on = true;
    v->track = track;
    v->id = id;
    v->choke = s->choke;
    v->data = s->buf->data;
    v->at = s->buf->at;
    v->heldEnd = held;
    v->ch = s->buf->channels == 2 ? 2 : 1;
    v->pos = (uint64_t)s->start << 32;
    v->end = end;
    const bool loops = set.pitched && s->loopEnd > s->loopStart && s->loopEnd <= end && s->loopEnd < held;
    v->loopStart = loops ? s->loopStart : 0;
    v->loopEnd = loops ? s->loopEnd : 0;
    v->inc = (uint64_t)(ratio * (double)kOne);
    v->delay = offset;
    v->relIn = kNoRelease;
    v->relStep = set.pitched ? 1.0f / (float)std::max<uint32_t>(set.releaseFrames, 64) : 0.0f;
    v->gl = g * (pan > 0.0f ? 1.0f - pan : 1.0f);
    v->gr = g * (pan < 0.0f ? 1.0f + pan : 1.0f);
    v->env = 0.0f;
    v->envStep = 1.0f / kAttackFrames;
    v->fade = 1.0f;
    v->fadeStep = 0.0f;
    v->age = ++ages_;
}

void RamSampler::release(uint8_t track, uint8_t id, uint32_t offset) {
    for (auto& v : voices_) {
        if (!v.on || v.track != track || v.id != id || v.relStep == 0.0f || v.relIn != kNoRelease) continue;
        if (v.fadeStep > 0.0f) continue;   // already going
        v.relIn = offset;
    }
}

void RamSampler::render(float* out, uint32_t frames, const float gain[kTracks]) {
    takeSets();
    uint8_t n = 0;
    int32_t whole = -1;
    for (auto& v : voices_) {
        if (!v.on) continue;
        const float tg = gain[v.track];
        const float gl = v.gl * tg, gr = v.gr * tg;
        const uint8_t ch = v.ch;
        /* The run the voice is in: d is frame lo of [lo, hi). */
        const int16_t* d = v.data;
        uint32_t lo = v.at, hi = v.heldEnd;
        Stream* st = v.stream >= 0 ? &streams_[v.stream] : nullptr;
        int16_t seam[4];
        bool late = false;
        auto fetch = [&](uint32_t f) {
            if (f + 1 < v.heldEnd || !st) { d = v.data; lo = v.at; hi = v.heldEnd; return true; }
            uint32_t first = 0, last = 0;
            const int16_t* p = st->ring.run(f, first, last);
            if (p && f + 1 < last) { d = p; lo = f; hi = last; return true; }
            /* Two runs meet here: the pair by itself. */
            const int16_t* q = p ? st->ring.frame(f + 1) : nullptr;
            if (!q) return false;
            for (uint8_t c = 0; c < ch; ++c) { seam[c] = p[c]; seam[ch + c] = q[c]; }
            d = seam;
            lo = f;
            hi = f + 2;
            return true;
        };
        uint32_t i = std::min(v.delay, frames);
        v.delay -= i;
        float env = v.env, fade = v.fade;
        uint64_t pos = v.pos;
        for (; i < frames; ++i) {
            if (v.relIn != kNoRelease) {
                if (v.relIn == 0) {
                    v.relIn = kNoRelease;
                    v.fadeStep = v.relStep;
                    v.loopEnd = 0;     // a released note plays out of its loop
                } else {
                    --v.relIn;
                }
            }
            uint32_t at = (uint32_t)(pos >> 32);
            if (v.loopEnd && at >= v.loopEnd) {
                pos -= (uint64_t)(v.loopEnd - v.loopStart) << 32;
                at = (uint32_t)(pos >> 32);
            }
            if (at + 1 >= v.end) { stop(v); break; }
            if ((at < lo || at + 1 >= hi) && !fetch(at)) {   // the card is late: silence, in time
                late = true;
                pos += v.inc;
                continue;
            }
            at -= lo;
            float l, r;
            if (v.inc == kOne) {
                l = d[at * ch];
                r = ch == 2 ? d[at * ch + 1] : l;
            } else {
                const float f = (float)(uint32_t)pos * (1.0f / 4294967296.0f);
                const float l0 = d[at * ch], l1 = d[(at + 1) * ch];
                l = l0 + (l1 - l0) * f;
                if (ch == 2) {
                    const float r0 = d[at * ch + 1], r1 = d[(at + 1) * ch + 1];
                    r = r0 + (r1 - r0) * f;
                } else {
                    r = l;
                }
            }
            if (env < 1.0f) { env += v.envStep; if (env > 1.0f) env = 1.0f; }
            if (v.fadeStep > 0.0f) {
                fade -= v.fadeStep;
                if (fade <= 0.0f) { stop(v); break; }
            }
            const float e = env * fade;
            out[2 * i]     += l * gl * e;
            out[2 * i + 1] += r * gr * e;
            pos += v.inc;
        }
        v.pos = pos;
        if (st) st->play.store((uint32_t)(pos >> 32), std::memory_order_relaxed);
        if (late) starved_.store(starved_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        v.env = env;
        v.fade = fade;
        if (v.on) ++n;
        if (v.on && v.track == kSample && v.id == SoundSet::kWhole) whole = (int32_t)(pos >> 32);
    }
    active_.store(n, std::memory_order_relaxed);
    wholeAt_.store(whole, std::memory_order_relaxed);
}

void RamSampler::stopAll() {
    for (auto& v : voices_) stop(v);
    active_.store(0, std::memory_order_relaxed);
}

} // namespace beatflow
