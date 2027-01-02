#include "boot_handover/logic.hpp"

#include <string.h>

namespace boot_handover {

/* ── Flash formats ───────────────────────────────────────────────────── */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

/* esp_rom_crc32_le(UINT32_MAX, seq, 4), what the bootloader checks. */
static uint32_t seqCrc(const uint8_t seq[4])
{
    uint32_t crc = 0;   // the ROM inverts its argument, UINT32_MAX here
    for (int i = 0; i < 4; ++i) {
        crc ^= seq[i];
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    return ~crc;
}

static constexpr size_t kSeqAt = 0, kStateAt = 24, kCrcAt = 28;

OtaEntry parseOtaEntry(const uint8_t raw[kOtaEntrySize])
{
    OtaEntry e;
    const uint32_t seq = rd32(raw + kSeqAt);
    if (seq == 0 || seq == UINT32_MAX || rd32(raw + kCrcAt) != seqCrc(raw + kSeqAt)) return e;
    e.seq = seq;
    e.slot = (uint8_t)((seq - 1) % 2);
    switch (rd32(raw + kStateAt)) {
        case 0:  e.state = OtaState::New; break;
        case 1:  e.state = OtaState::PendingVerify; break;
        case 2:  e.state = OtaState::Valid; break;
        case 3:  e.state = OtaState::Invalid; break;
        case 4:  e.state = OtaState::Aborted; break;
        default: e.state = OtaState::Undefined; break;
    }
    return e;
}

void buildOtaEntry(uint32_t seq, OtaState state, uint8_t out[kOtaEntrySize])
{
    memset(out, 0xFF, kOtaEntrySize);
    wr32(out + kSeqAt, seq);
    wr32(out + kStateAt, state == OtaState::Valid ? 2 : 0);
    wr32(out + kCrcAt, seqCrc(out + kSeqAt));
}

int newestOtaEntry(const OtaEntry ota[2])
{
    const bool a = ota[0].state != OtaState::None, b = ota[1].state != OtaState::None;
    if (a && b) return ota[1].seq > ota[0].seq ? 1 : 0;
    return a ? 0 : b ? 1 : -1;
}

bool TableScan::feed(const uint8_t e[kTableEntrySize])
{
    if (ended_ || broken_) return false;
    const uint16_t magic = (uint16_t)(e[0] | e[1] << 8);
    if (magic == 0x50AA) {
        const uint32_t offset = rd32(e + 4), size = rd32(e + 8);
        overlap_ |= offset < kLauncherOffset + kLauncherSize && offset + size > kLauncherOffset;
        if (e[2] == 0 && e[3] == 0) {
            factory_ = true;
            /* The bootloader keeps the last factory entry it meets. */
            found_ = offset == kLauncherOffset;
            launcherIndex_ = index_;
            size_ = size;
        }
    } else if (magic == 0xEBEB && !md5_) {
        md5_ = true;
    } else if (index_ != 0 && magic == 0xFFFF && e[2] == 0xFF && e[3] == 0xFF) {
        ended_ = true;
        return false;
    } else {
        broken_ = true;
        return false;
    }
    ++index_;
    return true;
}

bool TableScan::launcherListed() const
{
    /* The bootloader's count leaves the MD5 entry out, wherever it stands. */
    return ended_ && found_ && size_ != 0 && launcherIndex_ < index_ - (md5_ ? 1 : 0);
}

int TableScan::appendIndex() const
{
    /* A blank entry has to be left behind the rows: the bootloader wants an end.
     * Without an MD5 entry the count is the rows', and no board has such a table. */
    if (!ended_ || !md5_ || factory_ || overlap_ || index_ + kTableRows >= kTableEntries) return -1;
    return (int)index_;
}

static void tableRow(uint8_t out[kTableEntrySize], uint8_t type, uint8_t subtype, uint32_t offset, uint32_t size,
                     const char *label)
{
    memset(out, 0, kTableEntrySize);
    out[0] = 0xAA;
    out[1] = 0x50;
    out[2] = type;
    out[3] = subtype;
    wr32(out + 4, offset);
    wr32(out + 8, size);
    memcpy(out + 12, label, strlen(label));
}

void launcherTableRows(uint8_t out[kTableRows][kTableEntrySize])
{
    tableRow(out[0], 0, 0, kLauncherOffset, kLauncherSize, "launcher");           // app, factory
    tableRow(out[1], 1, 6, kLauncherOffset + kLauncherSize, 0x1000, "table_end");  // data, undefined: nobody's
}

bool launcherInTable(const uint8_t *raw, size_t len)
{
    TableScan scan;
    for (size_t at = 0; at + kTableEntrySize <= len && scan.feed(raw + at); at += kTableEntrySize) {}
    return scan.launcherListed();
}

int activeOtaEntry(const OtaEntry ota[2])
{
    int active = -1;
    for (int i = 0; i < 2; ++i) {
        const OtaState s = ota[i].state;
        if (s == OtaState::None || s == OtaState::Invalid || s == OtaState::Aborted) continue;
        if (active < 0 || ota[i].seq > ota[active].seq) active = i;
    }
    return active;
}

int firstSectorToErase(const OtaEntry ota[2]) { return activeOtaEntry(ota) == 0 ? 1 : 0; }

/* ── The record ──────────────────────────────────────────────────────── */

bool isStartFailure(Cause c)
{
    return c == Cause::Crash || c == Cause::Watchdog || c == Cause::TrialFailed;
}

bool operator==(const Record &a, const Record &b)
{
    return a.lastGood == b.lastGood && a.trial == b.trial && a.handing == b.handing && a.cause == b.cause &&
           a.failed == b.failed && a.want == b.want && a.starts == b.starts && a.run == b.run &&
           a.shorts == b.shorts && a.seen == b.seen && a.rr == b.rr && a.wd == b.wd;
}

/* ── In a slot ───────────────────────────────────────────────────────── */

static OtaState ownState(const SlotInput &in)
{
    OtaState st = OtaState::None;
    uint32_t seq = 0;
    for (const OtaEntry &e : in.ota) {
        if (e.state != OtaState::None && e.slot == in.self && e.seq >= seq) {
            seq = e.seq;
            st = e.state;
        }
    }
    return st;
}

/* Running and not on trial. New: a bootloader without rollback support, which
 * never makes a trial of it. */
static bool confirmed(OtaState st)
{
    return st == OtaState::Valid || st == OtaState::Undefined || st == OtaState::New;
}

/* The slot otadata names, when that is not the one running: the bootloader could
 * not load it, or an update has just been made the next one to start. */
static uint8_t namedInstead(const SlotInput &in)
{
    const int active = activeOtaEntry(in.ota);
    return active >= 0 && in.ota[active].slot != in.self ? in.ota[active].slot : kNoSlot;
}

/* The record a slot leaves behind when it gives the board away. */
static void leaveSlot(Record &rec, uint8_t self, bool proven)
{
    if (proven) {
        /* `handing` already set: power went between the two otadata erases and
         * the older entry started this slot. The one that began it stays. */
        if (!rec.handing || rec.lastGood == kNoSlot) rec.lastGood = self;
        rec.trial = kNoSlot;
    }
    rec.handing = 1;
    rec.run = kNoSlot;
}

SlotDecision decideSlotBoot(const SlotInput &in)
{
    SlotDecision d;
    d.rec = in.rec;
    Record &rec = d.rec;
    const OtaState own = ownState(in);

    /* Did the last run of this slot end early, and not on purpose? */
    bool shortRun = false;
    if (rec.run != kNoSlot && rec.run != in.self) {
        rec.shorts = 0;   // another firmware's
    } else if (rec.run == in.self && in.reset != Reset::Software && in.reset != Reset::DeepSleep) {
        shortRun = true;
        if (rec.shorts < UINT8_MAX) ++rec.shorts;
    }
    rec.run = in.dark ? kNoSlot : in.self;
    const bool failing = shortRun && rec.shorts >= kMaxStarts;

    const uint8_t passedOver = namedInstead(in);

    const bool powerUp = in.reset == Reset::PowerOn || in.reset == Reset::DeepSleep;
    const bool wants = own != OtaState::PendingVerify &&
                       (powerUp || failing || (passedOver != kNoSlot && in.reset != Reset::Brownout));

    if (!in.table || in.launcher == Image::Bad) rec.seen = 0;
    if (!wants || !in.table || in.launcher == Image::Bad) {
        rec.handing = 0;
        rec.rr = 0;
        return d;
    }
    if (in.launcher == Image::Unknown) {
        d.action = SlotAction::VerifyLauncher;
        d.rec = in.rec;
        return d;
    }

    leaveSlot(rec, in.self, confirmed(own));
    if (failing) {
        rec.cause = Cause::Crash;
        rec.failed = in.self;
        rec.shorts = 0;
    } else if (in.rolledBack != kNoSlot) {
        rec.cause = Cause::TrialFailed;
        rec.failed = in.rolledBack;
    } else if (passedOver != kNoSlot) {
        rec.cause = Cause::Crash;
        rec.failed = passedOver;
    }
    rec.want = 0;
    rec.rr = (uint8_t)in.reset;
    d.action = SlotAction::HandOver;
    return d;
}

SlotDecision decidePowerOff(const SlotInput &in)
{
    SlotDecision d;
    d.rec = in.rec;
    d.rec.run = kNoSlot;
    d.rec.shorts = 0;
    /* No time to verify an image here: the launcher having started this slot
     * is the proof. Without it the next power-up goes through
     * decideSlotBoot(), which verifies. And an update that waits for its
     * first start keeps its otadata entry. */
    if (!in.table || !in.rec.seen || in.launcher != Image::Good || !confirmed(ownState(in)) ||
        namedInstead(in) != kNoSlot)
        return d;
    leaveSlot(d.rec, in.self, true);
    d.rec.want = 0;
    d.rec.rr = 0;
    d.action = SlotAction::HandOver;
    return d;
}

SlotDecision decideRequest(const SlotInput &in, Cause cause, uint8_t want)
{
    SlotDecision d;
    d.rec = in.rec;
    const OtaState own = ownState(in);
    if (own == OtaState::PendingVerify || namedInstead(in) != kNoSlot || !in.table || in.launcher == Image::Bad)
        return d;
    if (in.launcher == Image::Unknown) {
        d.action = SlotAction::VerifyLauncher;
        return d;
    }
    leaveSlot(d.rec, in.self, confirmed(own));
    if (cause != Cause::None) {
        d.rec.cause = cause;
        d.rec.failed = kNoSlot;
    }
    d.rec.want = want;
    d.rec.shorts = 0;
    d.rec.rr = (uint8_t)Reset::Software;
    d.action = SlotAction::HandOver;
    return d;
}

Record afterGoodRun(const SlotInput &in)
{
    Record rec = in.rec;
    rec.run = kNoSlot;
    rec.shorts = 0;
    if (confirmed(ownState(in))) rec.trial = kNoSlot;
    return rec;
}

/* ── In the launcher ─────────────────────────────────────────────────── */

static bool startable(const SlotImage images[2], uint8_t slot, uint8_t self)
{
    return slot < 2 && slot != self && images[slot].present && !images[slot].launcher;
}

uint8_t escapeSlot(uint8_t starts, bool nvsOk, uint8_t self, const Record &rec, const SlotImage images[2])
{
    if (nvsOk && starts < maxStarts(self)) return kNoSlot;
    const bool lastFails = isStartFailure(rec.cause) && rec.failed == rec.lastGood;
    if (nvsOk && lastFails && startable(images, 1 - rec.lastGood, self)) return 1 - rec.lastGood;
    if (nvsOk && startable(images, rec.lastGood, self)) return rec.lastGood;
    for (uint8_t s = 0; s < 2; ++s)
        if (startable(images, s, self)) return s;
    return kNoSlot;
}

LauncherDecision decideLauncher(const LauncherInput &in)
{
    LauncherDecision d;
    d.rec = in.rec;
    Record &rec = d.rec;

    if (in.self != kNoSlot) {
        d.outcome = Outcome::InstallSelf;
        if (in.wdKnown) rec.wd = in.wd;
        return d;
    }

    const int newest = newestOtaEntry(in.ota);
    if (newest >= 0) {
        /* otadata names a slot and yet the launcher runs: the trial there was
         * aborted, or its image does not load. */
        d.rolledBack = in.ota[newest].slot;
        d.eraseOtadata = true;
    } else if (rec.trial != kNoSlot && rec.run == rec.trial && !rec.handing) {
        /* It ran and was not confirmed, and the bootloader was cut while it
         * marked the entry. */
        d.rolledBack = rec.trial;
    }

    if (d.rolledBack != kNoSlot) {
        rec.cause = Cause::TrialFailed;
        rec.failed = d.rolledBack;
    } else if (rec.cause == Cause::None && rec.handing && in.wdKnown && in.wd > rec.wd && rec.starts <= 1) {
        /* Any other cause explains the reset already, and with starts > 1 it
         * may have been for the launcher itself. */
        rec.cause = Cause::Watchdog;
        rec.failed = rec.lastGood;
    }
    if (!rec.handing || rec.rr == 0) rec.rr = (uint8_t)in.reset;
    rec.trial = kNoSlot;
    rec.run = kNoSlot;
    if (in.wdKnown) rec.wd = in.wd;

    const bool failure = isStartFailure(rec.cause);
    const bool lastStarts = startable(in.images, rec.lastGood, kNoSlot);

    d.want = rec.want;
    if (in.charge && lastStarts && !(failure && rec.failed == rec.lastGood)) {
        d.outcome = Outcome::PassCharge;
        d.slot = rec.lastGood;
    } else if (failure) {
        d.outcome = Outcome::DidNotStart;
        d.slot = rec.failed;
    } else if (rec.cause == Cause::User || rec.cause == Cause::LauncherUpdated || !lastStarts) {
        d.outcome = Outcome::MenuWaiting;
    } else {
        d.outcome = Outcome::MenuCountdown;
        d.slot = rec.lastGood;
    }

    d.cause = rec.cause;
    /* A failure is shown until a firmware is started; the rest is about this
     * start only. */
    if (!failure) {
        rec.cause = Cause::None;
        rec.failed = kNoSlot;
    }
    rec.want = 0;
    rec.handing = 0;
    return d;
}

StartPlan planStart(uint8_t slot, bool confirmedBefore, StartBy by, const OtaEntry ota[2], const Record &old)
{
    StartPlan p;
    p.rec = old;
    p.rec.trial = confirmedBefore ? kNoSlot : slot;
    p.rec.starts = 0;
    p.rec.handing = 0;
    p.rec.run = kNoSlot;
    if (by == StartBy::Person) p.rec.shorts = 0;
    if (by == StartBy::Escape) {
        p.rec.cause = Cause::LauncherFailed;
        p.rec.failed = kNoSlot;
        p.rec.seen = 0;
    } else {
        p.rec.seen = 1;
        if (by != StartBy::Charge) {
            p.rec.cause = Cause::None;
            p.rec.failed = kNoSlot;
        }
    }

    const int newest = newestOtaEntry(ota);
    uint32_t seq = slot + 1u;
    if (newest >= 0) {
        while (seq <= ota[newest].seq) seq += 2;
        p.sector = newest == 0 ? 1 : 0;
    }
    buildOtaEntry(seq, confirmedBefore ? OtaState::Valid : OtaState::New, p.entry);
    return p;
}

/* ── The countdown ───────────────────────────────────────────────────── */

Countdown::State Countdown::update(uint32_t nowMs, uint32_t held, uint32_t turns)
{
    if (state_ != State::Running) return state_;
    if (first_) {
        /* What is down since power-up is a stuck pad or a hand that rests
         * there: only a change counts. */
        first_ = false;
        held_ = held;
        turns_ = turns;
    }
    if (held != held_ || turns != turns_) return state_ = State::Stopped;
    if (nowMs - start_ >= kCountdownMs) state_ = State::Expired;
    return state_;
}

uint32_t Countdown::leftMs(uint32_t nowMs) const
{
    const uint32_t gone = nowMs - start_;
    return gone >= kCountdownMs ? 0 : kCountdownMs - gone;
}

}  // namespace boot_handover
