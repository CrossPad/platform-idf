// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/RamSampler.hpp"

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
            if (v.on && v.track == t && !holds(w, v.data)) v.on = false;
        set_[t] = w;
        acked_[t].store(w, std::memory_order_release);
    }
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
    const uint32_t end = s->end && s->end <= s->buf->frames ? s->end : s->buf->frames;
    if (s->start >= end) return;
    if (s->choke) {
        for (auto& v : voices_)
            if (v.on && v.track == track && v.choke == s->choke && v.fadeStep == 0.0f) v.fadeStep = 1.0f / kCutFrames;
    }
    Voice* v = claim();
    v->on = false;   // stolen: cut where it is, not faded -- its slot is wanted now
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
    v->ch = s->buf->channels == 2 ? 2 : 1;
    v->pos = (uint64_t)s->start << 32;
    v->end = end;
    const bool loops = set.pitched && s->loopEnd > s->loopStart && s->loopEnd <= end;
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
        const int16_t* d = v.data;
        const uint8_t ch = v.ch;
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
            if (at + 1 >= v.end) { v.on = false; break; }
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
                if (fade <= 0.0f) { v.on = false; break; }
            }
            const float e = env * fade;
            out[2 * i]     += l * gl * e;
            out[2 * i + 1] += r * gr * e;
            pos += v.inc;
        }
        v.pos = pos;
        v.env = env;
        v.fade = fade;
        if (v.on) ++n;
        if (v.on && v.track == kSample && v.id == SoundSet::kWhole) whole = (int32_t)(pos >> 32);
    }
    active_.store(n, std::memory_order_relaxed);
    wholeAt_.store(whole, std::memory_order_relaxed);
}

void RamSampler::stopAll() {
    for (auto& v : voices_) v.on = false;
    active_.store(0, std::memory_order_relaxed);
}

} // namespace beatflow
