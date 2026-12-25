// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/BeatEngine.hpp"

#include <algorithm>
#include <cmath>

namespace beatflow {

namespace {
/* Event flags, the render's own: recorded in the pass under way (played as
 * it was hit, not again by the sequence), and played already this pass. */
constexpr uint16_t kFresh = 1u << 0;
constexpr uint16_t kFired = 1u << 1;
constexpr uint16_t kOwnFlags = kFresh | kFired;
/* Swing moves a sixteenth's off-beat (tick 24 of every 48) by up to half a
 * sixteenth: 100 % is a triplet feel and a bit. */
constexpr uint16_t kSwingMax = kPpq / 8;   // 12 ticks

uint16_t swung(uint16_t tick, uint8_t swing) {
    if (!swing || tick % (kPpq / 2) != kPpq / 4) return tick;
    return (uint16_t)(tick + (uint32_t)kSwingMax * swing / 100);
}
} // namespace

BeatEngine::BeatEngine() {
    beat_.seqs[0].used = true;               // a new beat starts with A ready
    setSampleRate(44100);
    publish();
}

void BeatEngine::setSampleRate(uint32_t sr) {
    sr_ = sr ? sr : 44100;
    const float bpm = std::clamp(beat_.bpm, 40.0f, 240.0f);
    const double spt = (double)sr_ * 60.0 / ((double)bpm * kPpq);
    sptQ16_ = (uint64_t)(spt * 65536.0);
}

uint32_t BeatEngine::tickToSample(uint32_t tick) const { return (uint32_t)(((uint64_t)tick * sptQ16_) >> 16); }

uint32_t BeatEngine::loopSamples() const {
    return tickToSample(beat_.seqs[cur_].lengthTicks());
}

uint16_t BeatEngine::nowTick() const {
    const uint32_t t = sptQ16_ ? (uint32_t)(((uint64_t)pos_ << 16) / sptQ16_) : 0;
    const uint32_t len = beat_.seqs[cur_].lengthTicks();
    return (uint16_t)(len ? t % len : 0);
}

// ── rings ────────────────────────────────────────────────────────────────

bool BeatEngine::pushHit(const Hit& h) {
    const uint32_t head = hitHead_.load(std::memory_order_relaxed);
    if (head - hitTail_.load(std::memory_order_acquire) >= kHitRing) return false;
    hits_[head % kHitRing] = h;
    hitHead_.store(head + 1, std::memory_order_release);
    return true;
}

bool BeatEngine::pushCmd(const Cmd& c) {
    const uint32_t head = cmdHead_.load(std::memory_order_relaxed);
    if (head - cmdTail_.load(std::memory_order_acquire) >= kCmdRing) return false;
    cmds_[head % kCmdRing] = c;
    cmdHead_.store(head + 1, std::memory_order_release);
    return true;
}

// ── the render ───────────────────────────────────────────────────────────

void BeatEngine::process(uint32_t frames) {
    for (uint32_t t = cmdTail_.load(std::memory_order_relaxed); t != cmdHead_.load(std::memory_order_acquire); ++t) {
        runCmd(cmds_[t % kCmdRing]);
        cmdTail_.store(t + 1, std::memory_order_release);
    }
    for (uint32_t t = hitTail_.load(std::memory_order_relaxed); t != hitHead_.load(std::memory_order_acquire); ++t) {
        runHit(hits_[t % kHitRing]);
        hitTail_.store(t + 1, std::memory_order_release);
    }
    if (!playing_) {
        publish();
        return;
    }
    uint32_t done = 0;
    while (done < frames) {
        const uint32_t loop = loopSamples();
        if (!loop) break;
        if (pos_ >= loop) { loopEnd(); pos_ = 0; continue; }
        const uint32_t n = std::min(frames - done, loop - pos_);
        fireRange(pos_, pos_ + n, done - pos_);
        for (uint8_t t = 0; t < kTracks; ++t)
            if (sounds_ && frozenNow(t) && audible(t)) sounds_->stream(t, frozen_[t]->pcm + 2 * (size_t)pos_, done, n);
        // Sequenced notes end when their length has played.
        for (uint8_t i = 0; i < heldCount_;) {
            Held& h = held_[i];
            if (h.live) { ++i; continue; }
            if (h.left <= n) {
                if (sounds_) sounds_->release(h.track, h.id, done + h.left);
                held_[i] = held_[--heldCount_];
                continue;
            }
            h.left -= n;
            ++i;
        }
        pos_ += n;
        done += n;
        if (pos_ >= loop) { loopEnd(); pos_ = 0; }
    }
    publish();
}

/* The events whose (swung) sample falls in [a, b) of the loop, played at
 * their offset into the block: @p base maps a loop sample to it. */
void BeatEngine::fireRange(uint32_t a, uint32_t b, uint32_t base) {
    Seq& seq = beat_.seqs[cur_];
    const uint8_t swing = beat_.swing;
    for (uint8_t t = 0; t < kTracks; ++t) {
        if (frozenNow(t)) continue;   // its audio plays instead (process())
        EventList& list = seq.tracks[t];
        const bool on = audible(t);
        for (uint16_t i = 0; i < list.count; ++i) {
            Event& e = list.ev[i];
            if (e.flags & kOwnFlags) continue;
            /* Sorted by tick and swing only ever delays: past b unswung,
             * nothing further in the list is due in this range. */
            if (tickToSample(e.tick) >= b) break;
            const uint32_t s = tickToSample(swung(e.tick, swing));
            if (s >= b) continue;                        // a swung off-beat, due in a later block
            e.flags |= kFired;
            if (s < a || !on || !sounds_) continue;      // passed (a jump, a change) or not heard
            const uint32_t at = s + base;
            sounds_->trigger(t, e.id, e.vel, at);
            if (isMelodic(t) && heldCount_ < kHeldMax) {
                const uint32_t len = e.len ? tickToSample(e.len) : tickToSample(kPpq / 4);
                held_[heldCount_++] = Held{t, e.id, false, len + (s - a), e.tick};
            }
        }
    }
    if (metronome_ && rec_ >= 0 && sounds_) {
        const uint32_t beat = tickToSample(kPpq);
        for (uint32_t k = beat ? (a + beat - 1) / beat : 0; beat && k * beat < b; ++k) {
            if (k * beat >= a) sounds_->click(k % 4 == 0, k * beat + base);
        }
    }
}

void BeatEngine::loopEnd() {
    beginWrite();
    for (auto& list : beat_.seqs[cur_].tracks)
        for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags &= (uint16_t)~kOwnFlags;
    endWrite();
    if (rec_ >= 0) endPass();
    uint8_t next = cur_;
    if (chainOn_ && beat_.chainLen) {
        if (chainLeft_ > 1) {
            --chainLeft_;
        } else {
            chainPos_ = (uint8_t)((chainPos_ + 1) % beat_.chainLen);
            chainLeft_ = std::max<uint8_t>(1, beat_.chain[chainPos_].repeats);
            next = beat_.chain[chainPos_].seq;
        }
    } else if (queued_ >= 0) {
        next = (uint8_t)queued_;
        queued_ = -1;
    }
    cur_ = next;
}

/* The pass under way, if it recorded anything, becomes one undo step. */
void BeatEngine::endPass() {
    if (passHits_ && poolUsed_ > passFirst_) {
        if (undoCount_ == kUndoMax) {
            const uint16_t drop = undo_[0].count;
            std::memmove(&pool_[0], &pool_[drop], (poolUsed_ - drop) * sizeof(Event));
            poolUsed_ -= drop;
            std::memmove(&undo_[0], &undo_[1], (kUndoMax - 1) * sizeof(UndoEntry));
            --undoCount_;
            for (uint16_t i = 0; i < undoCount_; ++i) undo_[i].first -= drop;
            passFirst_ -= drop;
        }
        undo_[undoCount_++] = UndoEntry{cur_, (uint8_t)rec_, passFirst_, (uint16_t)(poolUsed_ - passFirst_)};
    }
    passHits_ = false;
    passFirst_ = poolUsed_;
}

void BeatEngine::runHit(const Hit& h) {
    if (h.track >= kTracks) return;
    const bool recording = playing_ && rec_ == h.track;
    if (h.vel) {
        if (sounds_ && audible(h.track)) sounds_->trigger(h.track, h.id, h.vel, 0);
        if (isMelodic(h.track)) {
            for (uint8_t i = 0; i < heldCount_; ++i)
                if (held_[i].live && held_[i].track == h.track && held_[i].id == h.id) held_[i] = held_[--heldCount_];
            if (heldCount_ < kHeldMax) held_[heldCount_++] = Held{h.track, h.id, true, 0, nowTick()};
        }
        if (!recording) return;
        const uint32_t len = beat_.seqs[cur_].lengthTicks();
        uint32_t tick = nowTick();
        if (const uint16_t q = quantTicks(beat_.quant)) tick = (tick + q / 2) / q * q;
        if (len) tick %= len;
        Event e{(uint16_t)tick, h.id, h.vel, 0, kFresh};
        thaw(cur_, h.track);
        beginWrite();
        const bool ok = beat_.seqs[cur_].tracks[h.track].insert(e);
        beat_.seqs[cur_].used = true;
        endWrite();
        ++edits_;
        if (ok && poolUsed_ < kUndoPool) {
            pool_[poolUsed_++] = Event{e.tick, e.id, e.vel, 0, 0};
            passHits_ = true;
        }
        return;
    }
    // A release: only the notes hold.
    if (!isMelodic(h.track)) return;
    for (uint8_t i = 0; i < heldCount_; ++i) {
        Held& hd = held_[i];
        if (!hd.live || hd.track != h.track || hd.id != h.id) continue;
        if (sounds_) sounds_->release(h.track, h.id, 0);
        if (recording) {
            const uint32_t len = beat_.seqs[cur_].lengthTicks();
            uint32_t start = hd.startTick;
            if (const uint16_t q = quantTicks(beat_.quant)) start = (start + q / 2) / q * q;
            if (len) start %= len;
            const uint32_t now = nowTick();
            uint32_t dur = now >= hd.startTick ? now - hd.startTick : now + len - hd.startTick;
            dur = std::max<uint32_t>(dur, kPpq / 8);
            EventList& list = beat_.seqs[cur_].tracks[h.track];
            thaw(cur_, h.track);
            ++edits_;
            beginWrite();
            for (uint16_t k = 0; k < list.count; ++k) {
                Event& e = list.ev[k];
                if ((e.flags & kFresh) && e.id == h.id && e.tick == start && e.len == 0) {
                    e.len = (uint16_t)dur;
                    break;
                }
            }
            endWrite();
            for (uint16_t k = poolUsed_; k > passFirst_; --k) {
                Event& p = pool_[k - 1];
                if (p.id == h.id && p.tick == start && p.len == 0) { p.len = (uint16_t)dur; break; }
            }
        }
        held_[i] = held_[--heldCount_];
        return;
    }
}

void BeatEngine::releaseHeld(uint8_t track, uint32_t offset) {
    for (uint8_t i = 0; i < heldCount_;) {
        const Held h = held_[i];
        if (track != 0xFF && h.track != track) { ++i; continue; }
        if (sounds_) sounds_->release(h.track, h.id, offset);
        held_[i] = held_[--heldCount_];
    }
}

void BeatEngine::runCmd(const Cmd& c) {
    auto clearFlags = [this] {
        for (auto& list : beat_.seqs[cur_].tracks)
            for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags &= (uint16_t)~kOwnFlags;
    };
    switch (c.type) {
    case CmdType::SetBpm: case CmdType::SetSwing: case CmdType::SetQuant: case CmdType::NewSeq: case CmdType::CopySeq:
    case CmdType::SetBars: case CmdType::Rename: case CmdType::Undo: case CmdType::ClearPad: case CmdType::ClearTrack:
    case CmdType::ChainAdd: case CmdType::ChainClear: case CmdType::Load:
        ++edits_;
        break;
    default: break;
    }
    switch (c.type) {
    case CmdType::Play:
        if (playing_) break;
        beginWrite(); clearFlags(); endWrite();
        pos_ = 0;
        playing_ = true;
        if (chainOn_ && beat_.chainLen) {
            chainPos_ = 0;
            chainLeft_ = std::max<uint8_t>(1, beat_.chain[0].repeats);
            cur_ = beat_.chain[0].seq;
        }
        break;
    case CmdType::Stop:
        if (rec_ >= 0) endPass();
        rec_ = -1;
        playing_ = false;
        queued_ = -1;
        releaseHeld(0xFF, 0);
        beginWrite(); clearFlags(); endWrite();
        pos_ = 0;
        break;
    case CmdType::Record:
        if (c.a >= kTracks) break;
        if (rec_ == (int8_t)c.a) { endPass(); rec_ = -1; break; }
        if (rec_ >= 0) endPass();
        rec_ = (int8_t)c.a;
        passHits_ = false;
        passFirst_ = poolUsed_;
        if (!playing_) {
            beginWrite(); clearFlags(); endWrite();
            pos_ = 0;
            playing_ = true;
        }
        break;
    case CmdType::SetBpm: {
        const uint16_t tick = nowTick();
        beat_.bpm = std::clamp(c.f, 40.0f, 240.0f);
        setSampleRate(sr_);
        pos_ = tickToSample(tick);
        break;
    }
    case CmdType::SetSwing: beat_.swing = std::min<uint8_t>(c.a, 100); break;
    case CmdType::SetQuant: beat_.quant = (Quant)std::min<uint8_t>(c.a, (uint8_t)Quant::SixteenthT); break;
    case CmdType::Queue:
    case CmdType::Select:
        if (c.a >= kSeqs) break;
        if (!playing_ || c.type == CmdType::Select) {
            if (!playing_) { cur_ = c.a; pos_ = 0; queued_ = -1; }
            else queued_ = (int8_t)c.a;
        } else {
            queued_ = c.a == cur_ ? -1 : (int8_t)c.a;
        }
        break;
    case CmdType::NewSeq:
        for (uint8_t s = 0; s < kSeqs; ++s) {
            if (beat_.seqs[s].used) continue;
            beginWrite();
            beat_.seqs[s] = beat_.seqs[cur_];
            beat_.seqs[s].name[0] = 0;
            beat_.seqs[s].used = true;
            for (auto& list : beat_.seqs[s].tracks)
                for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags = 0;
            endWrite();
            if (playing_) queued_ = (int8_t)s;
            else cur_ = s;
            break;
        }
        break;
    case CmdType::CopySeq:
        if (c.a >= kSeqs || c.b >= kSeqs || c.a == c.b) break;
        thaw(c.b, 0xFF);
        beginWrite();
        beat_.seqs[c.b] = beat_.seqs[c.a];
        beat_.seqs[c.b].used = true;
        for (auto& list : beat_.seqs[c.b].tracks)
            for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags = 0;
        endWrite();
        break;
    case CmdType::SetBars:
        if (c.a >= kSeqs || (c.b != 1 && c.b != 2 && c.b != 4)) break;
        if (beat_.seqs[c.a].bars != c.b) thaw(c.a, 0xFF);
        beginWrite();
        beat_.seqs[c.a].bars = c.b;
        endWrite();
        if (c.a == cur_ && pos_ >= loopSamples()) pos_ = 0;
        break;
    case CmdType::Rename:
        if (c.a >= kSeqs) break;
        beginWrite();
        std::memcpy(beat_.seqs[c.a].name, c.text, sizeof(beat_.seqs[c.a].name));
        beat_.seqs[c.a].name[sizeof(beat_.seqs[c.a].name) - 1] = 0;
        endWrite();
        break;
    case CmdType::Undo: {
        /* The pass under way first, then the passes before it, newest first. */
        uint8_t seq = cur_, track = 0;
        uint16_t first = 0, count = 0;
        if (rec_ >= 0 && passHits_ && poolUsed_ > passFirst_) {
            seq = cur_; track = (uint8_t)rec_; first = passFirst_; count = (uint16_t)(poolUsed_ - passFirst_);
            passHits_ = false;
        } else if (undoCount_) {
            const UndoEntry& u = undo_[--undoCount_];
            seq = u.seq; track = u.track; first = u.first; count = u.count;
            if (passFirst_ > first) passFirst_ = first;
        } else {
            break;
        }
        thaw(seq, track);
        beginWrite();
        EventList& list = beat_.seqs[seq].tracks[track];
        for (uint16_t i = 0; i < count; ++i) {
            const Event& p = pool_[first + i];
            for (uint16_t k = 0; k < list.count; ++k) {
                Event& e = list.ev[k];
                if (e.tick == p.tick && e.id == p.id && e.vel == p.vel && e.len == p.len) {
                    std::memmove(&list.ev[k], &list.ev[k + 1], (list.count - k - 1) * sizeof(Event));
                    --list.count;
                    break;
                }
            }
        }
        endWrite();
        poolUsed_ = first;
        if (passFirst_ > poolUsed_) passFirst_ = poolUsed_;
        break;
    }
    case CmdType::ClearPad:
        if (c.a >= kTracks) break;
        thaw(cur_, c.a);
        beginWrite();
        beat_.seqs[cur_].tracks[c.a].removeId(c.b);
        endWrite();
        break;
    case CmdType::ClearTrack:
        if (c.a >= kTracks) break;
        thaw(cur_, c.a);
        beginWrite();
        beat_.seqs[cur_].tracks[c.a].clear();
        endWrite();
        break;
    case CmdType::Mute:
        if (c.a < kTracks) mute_[c.a] = c.b != 0;
        if (!audible(c.a)) releaseHeld(c.a, 0);
        break;
    case CmdType::Solo:
        if (c.a < kTracks) solo_[c.a] = c.b != 0;
        for (uint8_t t = 0; t < kTracks; ++t)
            if (!audible(t)) releaseHeld(t, 0);
        break;
    case CmdType::Chain:
        chainOn_ = c.b != 0 && beat_.chainLen;
        if (chainOn_ && !playing_) {
            chainPos_ = 0;
            cur_ = beat_.chain[0].seq;
        } else if (chainOn_) {
            /* From the next loop's end: the chain's first step comes in there. */
            chainPos_ = (uint8_t)(beat_.chainLen - 1);
            chainLeft_ = 1;
        }
        break;
    case CmdType::ChainAdd:
        if (c.a >= kSeqs) break;
        beginWrite();
        if (beat_.chainLen && beat_.chain[beat_.chainLen - 1].seq == c.a) {
            uint8_t& r = beat_.chain[beat_.chainLen - 1].repeats;
            r = (uint8_t)std::min<int>(r + std::max<int>(1, c.b), 16);
        } else if (beat_.chainLen < kChainMax) {
            beat_.chain[beat_.chainLen++] = ChainStep{c.a, (uint8_t)std::max<int>(1, c.b)};
        }
        endWrite();
        break;
    case CmdType::ChainClear:
        beginWrite();
        beat_.chainLen = 0;
        endWrite();
        chainOn_ = false;
        break;
    case CmdType::Metronome: metronome_ = c.b != 0; break;
    case CmdType::Freeze:
        if (c.a < kTracks) frozen_[c.a] = static_cast<const FrozenAudio*>(c.ptr);
        break;
    case CmdType::Load:
        if (!c.ptr) break;
        if (rec_ >= 0) endPass();
        rec_ = -1;
        playing_ = false;
        releaseHeld(0xFF, 0);
        for (auto& f : frozen_) f = nullptr;
        beginWrite();
        beat_ = *static_cast<const BeatData*>(c.ptr);
        for (auto& seq : beat_.seqs)
            for (auto& list : seq.tracks)
                for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags = 0;
        endWrite();
        setSampleRate(sr_);
        cur_ = 0;
        queued_ = -1;
        chainOn_ = false;
        pos_ = 0;
        undoCount_ = 0;
        poolUsed_ = passFirst_ = 0;
        passHits_ = false;
        break;
    }
}

bool BeatEngine::audible(uint8_t track) const {
    if (track >= kTracks || mute_[track]) return false;
    bool anySolo = false;
    for (bool on : solo_) anySolo |= on;
    return !anySolo || solo_[track];
}

bool BeatEngine::frozenNow(uint8_t track) const {
    const FrozenAudio* f = frozen_[track];
    return f && f->pcm && f->seq == cur_ && f->frames == loopSamples();
}

void BeatEngine::thaw(uint8_t seq, uint8_t track) {
    for (uint8_t t = 0; t < kTracks; ++t)
        if (frozen_[t] && frozen_[t]->seq == seq && (track == 0xFF || track == t)) frozen_[t] = nullptr;
}

uint32_t BeatEngine::loopFrames(int s) const {
    return s >= 0 && s < kSeqs ? tickToSample(beat_.seqs[s].lengthTicks()) : 0;
}

// ── readers ──────────────────────────────────────────────────────────────

void BeatEngine::publish() {
    statusGen_.fetch_add(1, std::memory_order_acq_rel);
    pub_.playing = playing_;
    pub_.rec = rec_;
    pub_.current = cur_;
    pub_.queued = queued_;
    pub_.chainPos = chainPos_;
    pub_.chainOn = chainOn_;
    pub_.bpm = beat_.bpm;
    pub_.swing = beat_.swing;
    pub_.quant = beat_.quant;
    pub_.tick = playing_ ? nowTick() : 0;
    pub_.bars = beat_.seqs[cur_].bars;
    pub_.metronome = metronome_;
    for (int t = 0; t < kTracks; ++t) {
        pub_.mute[t] = mute_[t];
        pub_.solo[t] = solo_[t];
        pub_.frozen[t] = frozen_[t];
        pub_.frozenLive[t] = frozenNow((uint8_t)t);
    }
    pub_.undoSteps = (uint16_t)(undoCount_ + (passHits_ ? 1 : 0));
    pub_.gen = gen_.load(std::memory_order_acquire);
    pub_.edits = edits_;
    statusGen_.fetch_add(1, std::memory_order_release);
}

BeatEngine::Status BeatEngine::status() const {
    Status s;
    for (int tries = 0; tries < 100; ++tries) {
        const uint32_t g = statusGen_.load(std::memory_order_acquire);
        if (g & 1u) continue;
        s = pub_;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (statusGen_.load(std::memory_order_relaxed) == g) break;
    }
    return s;
}

bool BeatEngine::readSeq(int s, Seq& out) const {
    if (s < 0 || s >= kSeqs) return false;
    for (int tries = 0; tries < 1000; ++tries) {
        const uint32_t g = gen_.load(std::memory_order_acquire);
        if (g & 1u) continue;
        out = beat_.seqs[s];
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gen_.load(std::memory_order_relaxed) == g) break;
    }
    for (auto& list : out.tracks)
        for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags &= (uint16_t)~kOwnFlags;
    return true;
}

bool BeatEngine::readSeqInfo(int s, SeqInfo& out) const {
    if (s < 0 || s >= kSeqs) return false;
    for (int tries = 0; tries < 1000; ++tries) {
        const uint32_t g = gen_.load(std::memory_order_acquire);
        if (g & 1u) continue;
        std::memcpy(out.name, beat_.seqs[s].name, sizeof out.name);
        out.bars = beat_.seqs[s].bars;
        out.used = beat_.seqs[s].used;
        out.events = 0;
        for (const auto& t : beat_.seqs[s].tracks) out.events = (uint16_t)(out.events + t.count);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gen_.load(std::memory_order_relaxed) == g) break;
    }
    out.name[sizeof out.name - 1] = 0;
    return true;
}

uint8_t BeatEngine::readChain(ChainStep* out) const {
    uint8_t len = 0;
    for (int tries = 0; tries < 1000; ++tries) {
        const uint32_t g = gen_.load(std::memory_order_acquire);
        if (g & 1u) continue;
        len = beat_.chainLen;
        std::memcpy(out, beat_.chain, sizeof beat_.chain);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gen_.load(std::memory_order_relaxed) == g) break;
    }
    return len;
}

void BeatEngine::readBeat(BeatData& out) const {
    for (int tries = 0; tries < 1000; ++tries) {
        const uint32_t g = gen_.load(std::memory_order_acquire);
        if (g & 1u) continue;
        out = beat_;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gen_.load(std::memory_order_relaxed) == g) break;
    }
    for (auto& seq : out.seqs)
        for (auto& list : seq.tracks)
            for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags &= (uint16_t)~kOwnFlags;
}

} // namespace beatflow
