// SPDX-License-Identifier: GPL-3.0-or-later
#include "beatflow/BeatEngine.hpp"

#include <algorithm>
#include <cmath>
#include <new>

#if defined(ESP_PLATFORM)
  #include <freertos/FreeRTOS.h>
  #include <freertos/task.h>
#else
  #include <chrono>
  #include <thread>
#endif

namespace beatflow {

void aTick() {
#if defined(ESP_PLATFORM)
    vTaskDelay(1);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
}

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
/* What the render writes, copied whole: again until it wrote nothing meanwhile.
 * It can stand in the middle of a write for longer than this can spin (an
 * interrupt, a beat being loaded), and giving up then had the screen show, and a
 * save could have kept, a beat of nothing. So it waits. */
template <class Copy> void steady(const std::atomic<uint32_t>& gen, Copy&& copy) {
    for (uint32_t tries = 1; tries < 500000; ++tries) {
        const uint32_t g = gen.load(std::memory_order_acquire);
        if (!(g & 1u)) {
            copy();
            std::atomic_thread_fence(std::memory_order_acquire);
            if (gen.load(std::memory_order_relaxed) == g) return;
        }
        if (tries % 1000 == 0) aTick();
    }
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
        hitting_ = true;
        runHit(hits_[t % kHitRing]);
        hitting_ = false;
        hitTail_.store(t + 1, std::memory_order_release);
    }
    if (!playing_) {
        repeatStopped(frames);
        endNotes(frames, 0);
        publish();
        return;
    }
    uint32_t done = 0;
    while (done < frames) {
        if (lead_) {
            const uint32_t n = std::min(frames - done, lead_);
            countIn(n, done);
            endNotes(n, done);
            lead_ -= n;
            done += n;
            continue;
        }
        const uint32_t loop = loopSamples();
        if (!loop) break;
        if (pos_ >= loop) { loopEnd(); pos_ = 0; continue; }
        const uint32_t n = std::min(frames - done, loop - pos_);
        fireRange(pos_, pos_ + n, done - pos_);
        fireRepeats(pos_, pos_ + n, done);
        for (uint8_t t = 0; t < kTracks; ++t)
            if (sounds_ && frozenNow(t) && audible(t)) sounds_->stream(t, frozen_[t]->pcm + 2 * (size_t)pos_, done, n);
        endNotes(n, done);
        pos_ += n;
        done += n;
        if (pos_ >= loop) { loopEnd(); pos_ = 0; }
    }
    publish();
}

void BeatEngine::endNotes(uint32_t n, uint32_t done) {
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
}

// ── note repeat ──────────────────────────────────────────────────────────

void BeatEngine::soundRepeat(const Rep& r, uint32_t offset, uint32_t into) {
    if (!sounds_ || !audible(r.track)) return;
    sounds_->trigger(r.track, r.id, r.vel, offset);
    if (isMelodic(r.track) && heldCount_ < kHeldMax)
        held_[heldCount_++] = Held{r.track, r.id, false, tickToSample(repeatLen(r.track)) + into, 0};
}

/* The pad on the line at @p tick. Where the sequence has that hit already (the
 * pass before put it there) it is the sequence that plays it. */
void BeatEngine::fireRepeat(const Rep& r, uint16_t tick, uint32_t offset, uint32_t into) {
    const EventList& list = beat_.seqs[cur_].tracks[r.track];
    bool there = false;
    for (uint16_t i = 0; i < list.count && list.ev[i].tick <= tick; ++i) {
        const Event& e = list.ev[i];
        if (e.tick != tick || e.id != r.id) continue;
        if (!(e.flags & kFresh)) return;
        there = true;
    }
    soundRepeat(r, offset, into);
    if (rec_ == (int8_t)r.track && !there) record(r.track, Event{tick, r.id, r.vel, repeatLen(r.track), kFresh});
}

void BeatEngine::fireRepeats(uint32_t a, uint32_t b, uint32_t done) {
    if (!repeat_ || !repCount_ || !sptQ16_) return;
    const uint32_t len = beat_.seqs[cur_].lengthTicks(), from = (uint32_t)(((uint64_t)a << 16) / sptQ16_);
    for (uint32_t t = from > kSwingMax ? (from - kSwingMax) / repeat_ * repeat_ : 0; t < len; t += repeat_) {
        if (tickToSample(t) >= b) break;
        const uint32_t s = tickToSample(swung((uint16_t)t, beat_.swing));
        if (s < a || s >= b) continue;
        for (uint8_t i = 0; i < repCount_; ++i) fireRepeat(reps_[i], (uint16_t)t, done + s - a, s - a);
    }
}

void BeatEngine::repeatStopped(uint32_t frames) {
    const uint32_t step = tickToSample(repeat_);
    if (!step) return;
    for (uint8_t i = 0; i < repCount_; ++i) {
        Rep& r = reps_[i];
        for (; r.left < frames; r.left += step) soundRepeat(r, r.left, r.left);
        r.left -= frames;
    }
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
    if (metronome_ && (rec_ >= 0 || metroAlways_) && sounds_ && sptQ16_) {
        const uint32_t step = (uint32_t)kPpq / metroDiv_;
        for (uint32_t k = (uint32_t)(((uint64_t)a << 16) / sptQ16_) / step; tickToSample(k * step) < b; ++k) {
            const uint32_t at = tickToSample(k * step);
            if (at < a) continue;
            sounds_->click(k % metroDiv_ ? Click::Between : k / metroDiv_ % 4 ? Click::Beat : Click::Bar, at + base);
        }
    }
}

void BeatEngine::countIn(uint32_t n, uint32_t done) {
    const uint32_t beat = tickToSample(kPpq);
    if (!sounds_ || !beat) return;
    // Counted back from the first bar, so it lands on it.
    for (uint32_t left = lead_ / beat; left && left * beat > lead_ - n; --left)
        sounds_->click(left % 4 ? Click::Beat : Click::Bar, done + lead_ - left * beat);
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

/// One more step, the oldest one dropped when they are full.
void BeatEngine::pushUndo(const UndoEntry& u) {
    uint16_t drop = 0;
    if (undoCount_ == kUndoMax) {
        drop = undo_[0].count;
        std::memmove(&pool_[0], &pool_[drop], (poolUsed_ - drop) * sizeof(Event));
        poolUsed_ -= drop;
        std::memmove(&undo_[0], &undo_[1], (kUndoMax - 1) * sizeof(UndoEntry));
        --undoCount_;
        for (uint16_t i = 0; i < undoCount_; ++i) undo_[i].first -= drop;
        passFirst_ -= drop;
    }
    undo_[undoCount_] = u;
    undo_[undoCount_++].first -= drop;
}

/// @p seq (or its @p track) got another length or other notes: its DOUBLEs and
/// the steps taken out of it are not brought back over them.
void BeatEngine::forget(uint8_t seq, uint8_t track) {
    uint16_t kept = 0;
    for (uint16_t i = 0; i < undoCount_; ++i) {
        const UndoEntry& u = undo_[i];
        const bool gone = u.seq == seq && ((u.bars && track == 0xFF) || (u.removed && (track == 0xFF || track == u.track)));
        if (!gone) undo_[kept++] = u;
    }
    undoCount_ = kept;
}

void BeatEngine::record(uint8_t track, const Event& e) {
    thaw(cur_, track);
    beginWrite();
    const bool ok = beat_.seqs[cur_].tracks[track].insert(e);
    beat_.seqs[cur_].used = true;
    endWrite();
    ++edits_;
    if (ok && poolUsed_ < kUndoPool) {
        pool_[poolUsed_++] = Event{e.tick, e.id, e.vel, e.len, 0};
        passHits_ = true;
    }
}

/* A step is every hit of the pad inside its sixteenth. */
void BeatEngine::setStep(uint8_t track, const Event& ev) {
    Seq& q = beat_.seqs[cur_];
    if (track >= kTracks || ev.tick >= q.lengthTicks()) return;
    if (rec_ >= 0) endPass();            // what was played before it is a step of its own
    EventList& list = q.tracks[track];
    const uint16_t first = poolUsed_;
    bool there = false;
    thaw(cur_, track);
    beginWrite();
    for (uint16_t i = 0; i < list.count;) {
        Event& e = list.ev[i];
        if (e.id != ev.id || e.tick / kStepTicks != ev.tick / kStepTicks) { ++i; continue; }
        there = true;
        if (ev.vel) {
            e.vel = ev.vel;
            e.len = ev.len;
            ++i;
            continue;
        }
        if (poolUsed_ < kUndoPool) pool_[poolUsed_++] = Event{e.tick, e.id, e.vel, e.len, 0};
        std::memmove(&list.ev[i], &list.ev[i + 1], (list.count - i - 1) * sizeof(Event));
        --list.count;
    }
    if (ev.vel && !there) {
        const Event e{ev.tick, ev.id, ev.vel, ev.len, 0};
        if (list.insert(e) && poolUsed_ < kUndoPool) pool_[poolUsed_++] = e;
        q.used = true;
    }
    endWrite();
    if (poolUsed_ > first) pushUndo(UndoEntry{cur_, track, first, (uint16_t)(poolUsed_ - first), 0, !ev.vel});
    passFirst_ = poolUsed_;
}

/* The pass under way, if it recorded anything, becomes one undo step. */
void BeatEngine::endPass() {
    if (passHits_ && poolUsed_ > passFirst_)
        pushUndo(UndoEntry{cur_, (uint8_t)rec_, passFirst_, (uint16_t)(poolUsed_ - passFirst_), 0});
    passHits_ = false;
    passFirst_ = poolUsed_;
}

void BeatEngine::runHit(const Hit& h) {
    if (h.track >= kTracks) return;
    // A hit just before the count's end was meant for the one: it is recorded there.
    const bool recording = playing_ && rec_ == h.track && lead_ <= tickToSample(kPpq / 4);
    for (uint8_t i = 0; i < repCount_;) {
        if (reps_[i].track == h.track && reps_[i].id == h.id && (h.finger || !h.vel)) reps_[i] = reps_[--repCount_];
        else ++i;
    }
    if (h.vel && h.finger && repCount_ < kPads) {
        reps_[repCount_++] = Rep{h.track, h.id, h.vel, 0};
        if (repeat_) {
            /* On the line it is just late for, else from the next one. */
            const uint16_t tick = nowTick(), line = (uint16_t)(tick / repeat_ * repeat_);
            if (playing_ && tick - line <= repeat_ / 4 && tickToSample(swung(line, beat_.swing)) < pos_)
                fireRepeat(reps_[repCount_ - 1], line, 0, 0);
            return;
        }
    }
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
        record(h.track, Event{(uint16_t)tick, h.id, h.vel, 0, kFresh});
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
    case CmdType::ChainAdd: case CmdType::ChainClear: case CmdType::Load: case CmdType::Double: case CmdType::SetStep:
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
        lead_ = 0;
        queued_ = -1;
        repCount_ = 0;
        releaseHeld(0xFF, 0);
        beginWrite(); clearFlags(); endWrite();
        pos_ = 0;
        break;
    case CmdType::Record:
        if (c.a >= kTracks) break;
        if (rec_ == (int8_t)c.a && lead_) {       // again while it counts: not after all
            runCmd(Cmd{CmdType::Stop});
            break;
        }
        if (rec_ == (int8_t)c.a) { endPass(); rec_ = -1; break; }
        if (rec_ >= 0) endPass();
        rec_ = (int8_t)c.a;
        passHits_ = false;
        passFirst_ = poolUsed_;
        if (!playing_) {
            beginWrite(); clearFlags(); endWrite();
            pos_ = 0;
            playing_ = true;
            lead_ = tickToSample(kPpq) * 4u * countBars_;
        }
        break;
    case CmdType::SetBpm: {
        const uint16_t tick = nowTick();
        const uint32_t was = tickToSample(kPpq);
        beat_.bpm = std::clamp(c.f, 40.0f, 240.0f);
        setSampleRate(sr_);
        pos_ = tickToSample(tick);
        if (lead_ && was) lead_ = std::max<uint32_t>(1, (uint32_t)((uint64_t)lead_ * tickToSample(kPpq) / was));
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
        for (uint8_t s = c.a < kSeqs ? c.a : 0; s < kSeqs; ++s) {
            if (beat_.seqs[s].used) {
                if (c.a) break;
                continue;
            }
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
        forget(c.b);
        for (auto& list : beat_.seqs[c.b].tracks)
            for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags = 0;
        endWrite();
        break;
    case CmdType::SetBars:
        if (c.a >= kSeqs || !Seq::validBars(c.b)) break;
        if (beat_.seqs[c.a].bars != c.b) { thaw(c.a, 0xFF); forget(c.a); }
        beginWrite();
        beat_.seqs[c.a].bars = c.b;
        endWrite();
        if (c.a == cur_ && pos_ >= loopSamples()) pos_ = 0;
        break;
    case CmdType::Double: {
        if (c.a >= kSeqs || !beat_.seqs[c.a].canDouble()) break;
        if (rec_ >= 0) endPass();        // what was played before it is a step of its own
        const uint8_t was = beat_.seqs[c.a].bars;
        thaw(c.a, 0xFF);
        beginWrite();
        beat_.seqs[c.a].doubleUp();     // it plays on: the second half is ahead of it
        beat_.seqs[c.a].used = true;
        endWrite();
        pushUndo(UndoEntry{c.a, 0, poolUsed_, 0, was});
        passFirst_ = poolUsed_;
        break;
    }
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
        bool removed = false;
        if (rec_ >= 0 && passHits_ && poolUsed_ > passFirst_) {
            seq = cur_; track = (uint8_t)rec_; first = passFirst_; count = (uint16_t)(poolUsed_ - passFirst_);
            passHits_ = false;
        } else if (undoCount_) {
            const UndoEntry& u = undo_[--undoCount_];
            seq = u.seq; track = u.track; first = u.first; count = u.count; removed = u.removed;
            if (passFirst_ > first) passFirst_ = first;
            if (u.bars) {                // a DOUBLE: the second half goes again
                Seq& q = beat_.seqs[seq];
                thaw(seq, 0xFF);
                beginWrite();
                q.bars = u.bars;
                for (auto& list : q.tracks) list.count = list.before((uint16_t)q.lengthTicks());
                endWrite();
                if (seq == cur_ && pos_ >= loopSamples()) pos_ -= loopSamples();
                break;
            }
        } else {
            break;
        }
        thaw(seq, track);
        beginWrite();
        EventList& list = beat_.seqs[seq].tracks[track];
        for (uint16_t i = 0; i < count; ++i) {
            const Event& p = pool_[first + i];
            if (removed) { list.insert(p); continue; }
            // Its velocity or length may have been turned since.
            int at = -1;
            for (uint16_t k = 0; k < list.count; ++k) {
                const Event& e = list.ev[k];
                if (e.tick != p.tick || e.id != p.id) continue;
                if (at < 0) at = k;
                if (e.vel == p.vel && e.len == p.len) { at = k; break; }
            }
            if (at < 0) continue;
            std::memmove(&list.ev[at], &list.ev[at + 1], (list.count - at - 1) * sizeof(Event));
            --list.count;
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
        forget(cur_, c.a);
        break;
    case CmdType::ClearTrack:
        if (c.a >= kTracks) break;
        thaw(cur_, c.a);
        beginWrite();
        beat_.seqs[cur_].tracks[c.a].clear();
        endWrite();
        forget(cur_, c.a);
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
    case CmdType::SetStep: setStep(c.a, c.ev); break;
    case CmdType::Repeat:
        repeat_ = c.a;
        for (uint8_t i = 0; i < repCount_; ++i) reps_[i].left = 0;
        for (uint8_t i = 0; repeat_ && i < heldCount_;) {    // a note a finger holds goes over to the grid
            if (!held_[i].live) { ++i; continue; }
            if (sounds_) sounds_->release(held_[i].track, held_[i].id, 0);
            held_[i] = held_[--heldCount_];
        }
        break;
    case CmdType::Metronome:
        switch ((Metro)c.a) {
            case Metro::On: metronome_ = c.b != 0; break;
            case Metro::Always: metroAlways_ = c.b != 0; break;
            case Metro::Division: metroDiv_ = c.b == 2 || c.b == 4 ? c.b : 1; break;
            case Metro::CountIn: countBars_ = std::min<uint8_t>(c.b, 2); break;
        }
        break;
    case CmdType::Freeze:
        if (c.a < kTracks) frozen_[c.a] = static_cast<const FrozenAudio*>(c.ptr);
        break;
    case CmdType::Load:
        if (rec_ >= 0) endPass();
        rec_ = -1;
        playing_ = false;
        lead_ = 0;
        repCount_ = 0;
        releaseHeld(0xFF, 0);
        for (auto& f : frozen_) f = nullptr;
        beginWrite();
        if (c.ptr) {
            beat_ = *static_cast<const BeatData*>(c.ptr);
        } else {                       // a new one, at this tempo; built where it lies, it is over 100 kB
            const float bpm = beat_.bpm;
            new (&beat_) BeatData();
            beat_.bpm = bpm;
            beat_.seqs[0].used = true;
        }
        ++loads_;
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
    const uint32_t beat = tickToSample(kPpq);
    pub_.countIn = beat ? (uint8_t)((lead_ + beat - 1) / beat) : 0;
    for (int t = 0; t < kTracks; ++t) {
        pub_.mute[t] = mute_[t];
        pub_.solo[t] = solo_[t];
        pub_.frozen[t] = frozen_[t];
        pub_.frozenLive[t] = frozenNow((uint8_t)t);
    }
    pub_.undoSteps = (uint16_t)(undoCount_ + (passHits_ ? 1 : 0));
    pub_.gen = gen_.load(std::memory_order_acquire);
    pub_.edits = edits_;
    pub_.loads = loads_;
    statusGen_.fetch_add(1, std::memory_order_release);
}

BeatEngine::Status BeatEngine::status() const {
    Status s;
    steady(statusGen_, [&] { s = pub_; });
    return s;
}

bool BeatEngine::readSeq(int s, Seq& out) const {
    if (s < 0 || s >= kSeqs) return false;
    steady(gen_, [&] { out = beat_.seqs[s]; });
    for (auto& list : out.tracks)
        for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags &= (uint16_t)~kOwnFlags;
    return true;
}

bool BeatEngine::readSeqInfo(int s, SeqInfo& out) const {
    if (s < 0 || s >= kSeqs) return false;
    steady(gen_, [&] {
        std::memcpy(out.name, beat_.seqs[s].name, sizeof out.name);
        out.bars = beat_.seqs[s].bars;
        out.used = beat_.seqs[s].used;
        out.events = 0;
        for (const auto& t : beat_.seqs[s].tracks) out.events = (uint16_t)(out.events + t.count);
    });
    out.name[sizeof out.name - 1] = 0;
    return true;
}

uint8_t BeatEngine::readChain(ChainStep* out) const {
    uint8_t len = 0;
    steady(gen_, [&] {
        len = beat_.chainLen;
        std::memcpy(out, beat_.chain, sizeof beat_.chain);
    });
    return len;
}

void BeatEngine::readBeat(BeatData& out) const {
    steady(gen_, [&] { out = beat_; });
    for (auto& seq : out.seqs)
        for (auto& list : seq.tracks)
            for (uint16_t i = 0; i < list.count; ++i) list.ev[i].flags &= (uint16_t)~kOwnFlags;
}

} // namespace beatflow
