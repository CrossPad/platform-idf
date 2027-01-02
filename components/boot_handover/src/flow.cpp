#include "boot_handover/flow.hpp"

namespace boot_handover {

/* ── The record's keys ───────────────────────────────────────────────── */

const char *keyName(Key k)
{
    switch (k) {
        case Key::LastGood: return "last_good";
        case Key::Trial:    return "trial";
        case Key::Cause:    return "cause";
        case Key::Failed:   return "failed";
        case Key::Want:     return "want";
        case Key::Starts:   return "starts";
        case Key::Run:      return "run";
        case Key::Shorts:   return "shorts";
        case Key::Seen:     return "seen";
        case Key::Rr:       return "rr";
        case Key::Wd:       return "wd";
        case Key::Handing:  return "handing";
        case Key::Count:    break;
    }
    return "";
}

uint16_t keyGet(const Record &r, Key k)
{
    switch (k) {
        case Key::LastGood: return r.lastGood;
        case Key::Trial:    return r.trial;
        case Key::Cause:    return (uint8_t)r.cause;
        case Key::Failed:   return r.failed;
        case Key::Want:     return r.want;
        case Key::Starts:   return r.starts;
        case Key::Run:      return r.run;
        case Key::Shorts:   return r.shorts;
        case Key::Seen:     return r.seen;
        case Key::Rr:       return r.rr;
        case Key::Wd:       return r.wd;
        case Key::Handing:  return r.handing;
        case Key::Count:    break;
    }
    return 0;
}

void keySet(Record &r, Key k, uint16_t v)
{
    const uint8_t b = (uint8_t)v;
    switch (k) {
        case Key::LastGood: r.lastGood = b; break;
        case Key::Trial:    r.trial = b; break;
        case Key::Cause:    r.cause = (Cause)b; break;
        case Key::Failed:   r.failed = b; break;
        case Key::Want:     r.want = b; break;
        case Key::Starts:   r.starts = b; break;
        case Key::Run:      r.run = b; break;
        case Key::Shorts:   r.shorts = b; break;
        case Key::Seen:     r.seen = b; break;
        case Key::Rr:       r.rr = b; break;
        case Key::Wd:       r.wd = v; break;
        case Key::Handing:  r.handing = b; break;
        case Key::Count:    break;
    }
}

bool writeRecord(Port &port, const Record &from, const Record &to)
{
    for (uint8_t i = 0; i < (uint8_t)Key::Count; ++i) {
        const Key k = (Key)i;
        const uint16_t v = keyGet(to, k);
        if (v != keyGet(from, k) && !port.writeKey(k, v)) return false;
    }
    return true;
}

/* ── Shared steps ────────────────────────────────────────────────────── */

static void readOta(Port &port, OtaEntry out[2])
{
    uint8_t raw[2][kOtaEntrySize];
    port.readOtadata(raw);
    for (int i = 0; i < 2; ++i) out[i] = parseOtaEntry(raw[i]);
}

static TableScan scanTable(Port &port)
{
    TableScan scan;
    uint8_t entry[kTableEntrySize];
    for (size_t i = 0; i < kTableEntries && port.readTableEntry(i, entry) && scan.feed(entry); ++i) {}
    return scan;
}

static uint32_t launcherSizeInTable(Port &port) { return scanTable(port).launcherSize(); }

bool launcherPresent(Port &port) { return launcherSizeInTable(port) != 0 && port.launcherHeader(); }

static bool eraseBoth(Port &port, const OtaEntry ota[2])
{
    const int first = firstSectorToErase(ota);
    return port.eraseOtadata(first) && port.eraseOtadata(1 - first);
}

static bool slotInput(Port &port, uint8_t self, SlotInput &in, uint32_t &size)
{
    if (!port.readRecord(in.rec)) return false;
    in.self = self;
    readOta(port, in.ota);
    size = launcherSizeInTable(port);
    in.table = size != 0;
    return true;
}

/* Record first: without it the launcher would not know whom to start. A record
 * that cannot be written keeps the board in the slot. */
static bool handOver(Port &port, const SlotInput &in, const SlotDecision &d)
{
    return writeRecord(port, in.rec, d.rec) && eraseBoth(port, in.ota);
}

/* ── In a slot ───────────────────────────────────────────────────────── */

bool slotBoot(Port &port, Reset reset, uint8_t self, bool dark, uint8_t rolledBack)
{
    SlotInput in;
    uint32_t size;
    if (!slotInput(port, self, in, size)) return false;
    in.reset = reset;
    in.dark = dark;
    in.rolledBack = rolledBack;

    SlotDecision d = decideSlotBoot(in);
    if (d.action == SlotAction::VerifyLauncher) {
        in.launcher = port.verifyLauncher(size) ? Image::Good : Image::Bad;
        d = decideSlotBoot(in);
    }
    if (d.action == SlotAction::HandOver && handOver(port, in, d)) {
        port.restart();
        return true;
    }
    if (d.action == SlotAction::Stay) writeRecord(port, in.rec, d.rec);
    return false;
}

bool slotRequest(Port &port, uint8_t self, Cause cause, uint8_t want)
{
    SlotInput in;
    uint32_t size;
    if (!slotInput(port, self, in, size)) return false;
    SlotDecision d = decideRequest(in, cause, want);
    if (d.action == SlotAction::VerifyLauncher) {
        in.launcher = port.verifyLauncher(size) ? Image::Good : Image::Bad;
        d = decideRequest(in, cause, want);
    }
    if (d.action != SlotAction::HandOver || !handOver(port, in, d)) return false;
    port.restart();
    return true;
}

void slotPowerOff(Port &port, uint8_t self)
{
    SlotInput in;
    uint32_t size;
    if (!slotInput(port, self, in, size)) return;
    in.launcher = port.launcherHeader() ? Image::Good : Image::Bad;
    const SlotDecision d = decidePowerOff(in);
    if (d.action == SlotAction::HandOver) handOver(port, in, d);
    else                                  writeRecord(port, in.rec, d.rec);
}

void slotGoodRun(Port &port, uint8_t self)
{
    SlotInput in;
    if (!port.readRecord(in.rec)) return;
    in.self = self;
    readOta(port, in.ota);
    writeRecord(port, in.rec, afterGoodRun(in));
}

/* ── In the launcher ─────────────────────────────────────────────────── */

bool launcherStart(LauncherPort &port, uint8_t slot, uint8_t self, StartBy by)
{
    if (slot >= 2 || slot == self || !port.slotImage(slot).present) return false;
    OtaEntry ota[2];
    readOta(port, ota);
    Record rec;
    const bool known = port.readRecord(rec);
    const StartPlan p = planStart(slot, port.slotConfirmed(slot), by, ota, rec);
    if (known) writeRecord(port, rec, p.rec);
    if (!port.writeOtadata(p.sector, p.entry)) return false;
    port.restart();
    return true;
}

bool launcherBegin(LauncherPort &port, Reset reset, uint8_t self, uint8_t rtcStarts)
{
    Record rec;
    const bool known = port.readRecord(rec);
    if (known && (reset != Reset::Brownout || self != kNoSlot)) {
        Record next = rec;
        if (next.starts < UINT8_MAX) ++next.starts;
        if (next.starts < rtcStarts) next.starts = rtcStarts;
        writeRecord(port, rec, next);
        rec = next;
    }
    const SlotImage images[2] = {port.slotImage(0), port.slotImage(1)};
    const uint8_t slot = escapeSlot(known ? rec.starts : rtcStarts, known, self, rec, images);
    return slot != kNoSlot && launcherStart(port, slot, self, StartBy::Escape);
}

LauncherDecision launcherDecide(LauncherPort &port, const LauncherContext &ctx)
{
    LauncherInput in;
    in.reset = ctx.reset;
    in.self = ctx.self;
    in.charge = ctx.charge;
    in.wdKnown = ctx.wdKnown;
    in.wd = ctx.wd;
    const bool known = port.readRecord(in.rec);
    readOta(port, in.ota);
    in.images[0] = port.slotImage(0);
    in.images[1] = port.slotImage(1);
    const LauncherDecision d = decideLauncher(in);
    if (known) writeRecord(port, in.rec, d.rec);
    if (d.rolledBack != kNoSlot) port.slotRolledBack(d.rolledBack);
    if (d.eraseOtadata) eraseBoth(port, in.ota);
    return d;
}

static void clearStarts(LauncherPort &port)
{
    Record rec;
    if (!port.readRecord(rec) || rec.starts == 0) return;
    port.writeKey(Key::Starts, 0);
}

void launcherMenuUp(LauncherPort &port) { clearStarts(port); }
void launcherOff(LauncherPort &port) { clearStarts(port); }

/* Nothing is erased, so the table the bootloader knows stays whole: the blank
 * entry at `index` ends it until that entry's first four bytes are programmed,
 * the last write of all. A cut before leaves bytes behind the end that the next
 * try finds as its own. */
static bool appendLauncher(LauncherPort &port, size_t index)
{
    uint8_t rows[kTableRows][kTableEntrySize], there[kTableEntrySize];
    launcherTableRows(rows);
    for (size_t r = 0; r <= kTableRows; ++r) {
        if (!port.readTableEntry(index + r, there)) return false;
        for (size_t i = 0; i < kTableEntrySize; ++i)
            if (there[i] != 0xFF && (r == kTableRows || there[i] != rows[r][i])) return false;
    }
    const size_t at = index * kTableEntrySize;
    if (!port.programTable(at + kTableEntrySize, rows[1], kTableEntrySize) ||
        !port.programTable(at + kTableHead, rows[0] + kTableHead, kTableEntrySize - kTableHead))
        return false;
    /* A head that is half there is a table the bootloader refuses: again at
     * once. The same bits twice are harmless. */
    for (int i = 0; i < 5; ++i)
        if (port.programTable(at, rows[0], kTableHead)) return true;
    return false;
}

Install launcherInstallSelf(LauncherPort &port, uint8_t self)
{
    const TableScan table = scanTable(port);
    /* A board that never had a launcher: its table gets the entry once the
     * image stands there, so that it never names one that does not start. */
    const int append = table.launcherListed() ? -1 : table.appendIndex();
    if (!table.launcherListed() && append < 0) return Install::NoTable;
    const uint32_t size = append < 0 ? table.launcherSize() : kLauncherSize;
    /* The second try is for a flash that failed once; otadata still names this
     * slot, so a power cut in here starts the copy again. */
    if (!(port.copyToLauncher(self, size) && port.verifyLauncher(size)) &&
        !(port.copyToLauncher(self, size) && port.verifyLauncher(size)))
        return Install::CopyFailed;
    if (append >= 0) {
        if (!appendLauncher(port, (size_t)append) || !launcherSizeInTable(port)) return Install::NoTable;
    }

    Record rec;
    if (!port.readRecord(rec)) return Install::RecordFailed;
    Record next = rec;
    next.cause = Cause::LauncherUpdated;
    next.failed = kNoSlot;
    next.trial = kNoSlot;
    next.starts = 0;
    next.handing = 0;
    OtaEntry ota[2];
    readOta(port, ota);
    if (!writeRecord(port, rec, next) || !eraseBoth(port, ota)) return Install::RecordFailed;
    port.restart();
    return Install::Done;
}

}  // namespace boot_handover
