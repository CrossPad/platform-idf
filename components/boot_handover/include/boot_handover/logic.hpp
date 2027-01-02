/**
 * @file logic.hpp
 * @brief Who runs after a reset, the launcher or a slot, and what is written
 *        for it. Decisions only: no IDF, no flash, no clock. Host tests:
 *        main/tests/test_boot_handover.cpp.
 *
 * The launcher is the `factory` app at 0xC60000. The stock bootloader starts
 * it when otadata is empty and starts a slot when otadata names one. So a
 * firmware in a slot hands a power-up over by erasing otadata, and the
 * launcher starts a slot by writing it. What must outlive that restart is a
 * Record in the NVS namespace "launcher".
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace boot_handover {

constexpr uint32_t kLauncherOffset = 0xC60000;
constexpr uint32_t kLauncherSize   = 0x1D0000;

/* A signature may stand right behind an image (72 B today); image_len does not
 * count it. */
constexpr uint32_t kImageTail = 256;

/* How much of a slot is copied for an image of `imageLen`: its sectors, and the
 * ones its tail reaches into. 0: the image does not fit. */
constexpr uint32_t copyBytes(uint32_t imageLen, uint32_t room, uint32_t sector = 4096)
{
    if (!imageLen || imageLen > room) return 0;
    const uint32_t end = room - imageLen < kImageTail ? room : imageLen + kImageTail;
    const uint32_t bytes = (end + sector - 1) / sector * sector;
    return bytes > room ? room / sector * sector : bytes;
}
constexpr uint32_t kTableOffset    = 0x8000;
constexpr size_t   kTableEntrySize = 32;
constexpr size_t   kTableEntries   = 0xC00 / kTableEntrySize;
constexpr size_t   kOtaEntrySize   = 32;

constexpr uint8_t kNoSlot = 0xFF;   ///< slots are 0 (ota_0, "A") and 1 (ota_1, "B")

/** Starts in a row that ended early before the next one goes another way. */
constexpr uint8_t kMaxStarts = 3;
constexpr uint8_t kMaxCopyStarts = 8;       ///< of a launcher in a slot: a cut copy is worth more tries
constexpr uint8_t maxStarts(uint8_t self) { return self == kNoSlot ? kMaxStarts : kMaxCopyStarts; }
/** A slot that ran this long has started. */
constexpr uint32_t kGoodRunMs = 60 * 1000;
constexpr uint32_t kCountdownMs = 10 * 1000;

/* ── Inputs ──────────────────────────────────────────────────────────── */

enum class Reset : uint8_t {
    Unknown   = 0,
    PowerOn   = 1,   ///< also an EN pulse: the STM's link watchdog, a PC opening the port
    DeepSleep = 2,
    Software  = 3,
    Brownout  = 4,
    Crash     = 5,   ///< panic, any watchdog in the ESP
};

/** esp_ota_img_states_t, plus "no entry". */
enum class OtaState : uint8_t { None, New, PendingVerify, Valid, Invalid, Aborted, Undefined };

struct OtaEntry {
    uint32_t seq = 0;
    OtaState state = OtaState::None;   ///< None: blank or a wrong CRC
    uint8_t  slot = kNoSlot;
};

/** One of the two otadata sectors' first 32 bytes. */
OtaEntry parseOtaEntry(const uint8_t raw[kOtaEntrySize]);
/** `state`: Valid (no trial) or New (the bootloader makes it a trial). */
void buildOtaEntry(uint32_t seq, OtaState state, uint8_t out[kOtaEntrySize]);
/** Index of the entry with the highest sequence, whatever its state; -1 for none. */
int newestOtaEntry(const OtaEntry ota[2]);
/** Index of the entry the bootloader starts: the newest that is neither
 *  invalid nor aborted; -1 for none. */
int activeOtaEntry(const OtaEntry ota[2]);

/** Reads the raw partition table the way the bootloader does, entry by entry
 *  from 0x8000: entries behind the MD5 one count, the launcher's only when
 *  the bootloader's own entry count reaches it. */
class TableScan {
public:
    /** False: the end (or a broken entry), feed no more. */
    bool feed(const uint8_t entry[kTableEntrySize]);
    bool launcherListed() const;
    uint32_t launcherSize() const { return launcherListed() ? size_ : 0; }
    /** Where the launcher's entry can go in a table that was made without one:
     *  the blank entry that ends it. -1: the table is broken, names a factory
     *  app already, is full, or has something where the launcher goes. */
    int appendIndex() const;
private:
    size_t index_ = 0;
    size_t launcherIndex_ = 0;
    uint32_t size_ = 0;
    bool found_ = false, md5_ = false, ended_ = false, broken_ = false;
    bool factory_ = false, overlap_ = false;
};
/** What is written behind the MD5 entry of a table made without a launcher:
 *  the launcher's row, then a filler. The bootloader counts the rows without
 *  the MD5 one and then reads that many from the top, so the last row behind it
 *  is never read: the filler is that one. */
constexpr size_t kTableRows = 2;
/** The bytes that make the bootloader read a row (magic, type, subtype). */
constexpr size_t kTableHead = 4;
void launcherTableRows(uint8_t out[kTableRows][kTableEntrySize]);
bool launcherInTable(const uint8_t *raw, size_t len);

enum class Image : uint8_t { Unknown, Good, Bad };

/* ── The record ──────────────────────────────────────────────────────── */

/** Why the launcher runs, or what happened before it did. */
enum class Cause : uint8_t {
    None            = 0,
    User            = 1,   ///< asked for from a firmware
    Crash           = 2,   ///< a firmware kept ending early, or its image did not load
    Watchdog        = 3,   ///< the STM reset a firmware that fell silent
    LauncherFailed  = 4,   ///< the launcher kept ending early, a slot was started past it
    TrialFailed     = 5,   ///< a new firmware never confirmed itself
    LauncherUpdated = 6,
};
bool isStartFailure(Cause c);

struct Record {
    uint8_t  lastGood = kNoSlot;   ///< the confirmed slot that ran last
    uint8_t  trial    = kNoSlot;   ///< started by the launcher, not confirmed yet
    uint8_t  handing  = 0;         ///< a slot gave the board to the launcher, which has not taken it yet
    Cause    cause    = Cause::None;
    uint8_t  failed   = kNoSlot;   ///< the slot `cause` is about
    uint8_t  want     = 0;         ///< page the launcher opens on: 0 the map, 1 updates
    uint8_t  starts   = 0;         ///< launcher starts since its menu was last up
    uint8_t  run      = kNoSlot;   ///< the slot whose run has neither lasted nor ended on purpose
    uint8_t  shorts   = 0;         ///< runs in a row that ended early
    uint8_t  seen     = 0;         ///< the launcher itself started this slot: it works
    uint8_t  rr       = 0;         ///< Reset that began this power-up, for the reset log of the slot started next
    uint16_t wd       = 0;         ///< REG_ESP_RST_WD_TOTAL when the launcher last looked
};
bool operator==(const Record &a, const Record &b);

/* ── In a slot ───────────────────────────────────────────────────────── */

struct SlotInput {
    Reset    reset = Reset::Unknown;
    uint8_t  self = kNoSlot;
    OtaEntry ota[2];
    bool     table = false;             ///< launcherListed()
    Image    launcher = Image::Unknown; ///< Unknown: not verified yet, it takes a while
    bool     dark = false;              ///< the soft-off marker is set: this boot goes back to sleep
    uint8_t  rolledBack = kNoSlot;      ///< a rollback nobody was told about yet
    Record   rec;
};

enum class SlotAction : uint8_t {
    Stay,
    VerifyLauncher,   ///< ask again with SlotInput::launcher filled in; nothing to write
    HandOver,         ///< write the record, erase otadata, restart
};

struct SlotDecision {
    SlotAction action = SlotAction::Stay;
    Record     rec;
};

/** Right after boot, before the firmware starts anything. */
SlotDecision decideSlotBoot(const SlotInput &in);
/** The firmware is being switched off. HandOver: erase otadata, the next
 *  power-up then starts the launcher without coming through here.
 *  `launcher`: a look at the image's header, there is no time for more. */
SlotDecision decidePowerOff(const SlotInput &in);
/** The firmware gives the board to the launcher itself. Stay: it cannot. */
SlotDecision decideRequest(const SlotInput &in, Cause cause, uint8_t want);
/** The run has lasted kGoodRunMs. */
Record afterGoodRun(const SlotInput &in);

/* ── In the launcher ─────────────────────────────────────────────────── */

struct SlotImage {
    bool present = false;
    bool launcher = false;   ///< a launcher on trial or a leftover of one: never started as a firmware
};

/** Before anything that can hang: a launcher that has not reached its menu
 *  maxStarts() times in a row starts a firmware instead. kNoSlot: go on. */
uint8_t escapeSlot(uint8_t starts, bool nvsOk, uint8_t self, const Record &rec, const SlotImage images[2]);

struct LauncherInput {
    Reset     reset = Reset::Unknown;
    uint8_t   self = kNoSlot;           ///< kNoSlot: the installed copy
    OtaEntry  ota[2];
    SlotImage images[2];
    bool      charge = false;           ///< the STM woke the ESP for the charge screen only
    bool      wdKnown = false;
    uint16_t  wd = 0;                   ///< REG_ESP_RST_WD_TOTAL now
    Record    rec;
};

enum class Outcome : uint8_t {
    MenuCountdown,   ///< the menu, and `slot` after kCountdownMs without input
    MenuWaiting,     ///< the menu
    DidNotStart,     ///< the menu, saying that `slot` did not start
    PassCharge,      ///< start `slot` at once, it draws the charge screen
    InstallSelf,     ///< on trial in a slot: menu state, confirm, copy to the launcher partition
};

struct LauncherDecision {
    Outcome outcome = Outcome::MenuWaiting;
    uint8_t slot = kNoSlot;
    uint8_t want = 0;
    Cause   cause = Cause::None;       ///< what the menu says; `rec` keeps only a failure
    Record  rec;                       ///< write first
    bool    eraseOtadata = false;      ///< then this
    uint8_t rolledBack = kNoSlot;      ///< a trial that ended now: the slot registry gets it
};
LauncherDecision decideLauncher(const LauncherInput &in);

enum class StartBy : uint8_t { Person, Countdown, Charge, Escape };

struct StartPlan {
    Record  rec;                       ///< write first
    uint8_t sector = 0;                ///< then this entry
    uint8_t entry[kOtaEntrySize] = {};
};
/** `confirmed`: the slot's image has confirmed itself before, no trial. */
StartPlan planStart(uint8_t slot, bool confirmed, StartBy by, const OtaEntry ota[2], const Record &rec);

/** The order in which the two otadata sectors are erased: the entry in charge
 *  goes last, so a power cut in between starts the same slot again. */
int firstSectorToErase(const OtaEntry ota[2]);

/* ── The countdown ───────────────────────────────────────────────────── */

/** Ends in a start unless somebody touches the board. */
class Countdown {
public:
    enum class State : uint8_t { Running, Stopped, Expired };
    explicit Countdown(uint32_t startMs) : start_(startMs) {}
    /** `held`: a bit per pad, finger and encoder button that is down now.
     *  `turns`: any number that changes when the encoder turns. The first call
     *  takes what is down as given: make it as soon as the inputs can be read. */
    State update(uint32_t nowMs, uint32_t held, uint32_t turns);
    uint32_t leftMs(uint32_t nowMs) const;
private:
    uint32_t start_;
    uint32_t held_ = 0, turns_ = 0;
    bool first_ = true;
    State state_ = State::Running;
};

}  // namespace boot_handover
