/**
 * @file flow.hpp
 * @brief The decisions of logic.hpp carried out over a Port, in the order that
 *        survives a power cut after any single write. Portable: the board's
 *        Port is src/boot_handover.cpp, the host tests bring their own and cut
 *        the power at every step.
 */
#pragma once

#include "boot_handover/logic.hpp"

namespace boot_handover {

/** The record's NVS keys, in the order they are written: `handing` says that
 *  the rest is in place, so it goes last. */
enum class Key : uint8_t { LastGood, Trial, Failed, Cause, Want, Starts, Run, Shorts, Seen, Rr, Wd, Handing, Count };
const char *keyName(Key k);
uint16_t keyGet(const Record &rec, Key k);
void keySet(Record &rec, Key k, uint16_t value);

/** What a slot needs. */
class Port {
public:
    virtual ~Port() = default;
    /** False: NVS does not work, nothing is known and nothing may be written. */
    virtual bool readRecord(Record &out) = 0;
    /** Every change atomic on its own, all in flash on return. */
    virtual bool writeKey(Key k, uint16_t value) = 0;
    virtual void readOtadata(uint8_t out[2][kOtaEntrySize]) = 0;
    virtual bool eraseOtadata(int sector) = 0;
    /** Erases the sector first. */
    virtual bool writeOtadata(int sector, const uint8_t entry[kOtaEntrySize]) = 0;
    /** One 32-byte entry of the raw table at 0x8000. */
    virtual bool readTableEntry(size_t index, uint8_t out[kTableEntrySize]) = 0;
    virtual bool verifyLauncher(uint32_t partitionSize) = 0;
    /** The launcher partition starts like an image: quick, no hash. */
    virtual bool launcherHeader() = 0;
    /** Does not return on the board. */
    virtual void restart() = 0;
};

/** What the launcher needs besides: apart, so that a firmware carries none of
 *  it. */
class LauncherPort : public Port {
public:
    virtual SlotImage slotImage(uint8_t slot) = 0;
    /** The slot registry says this image has confirmed itself. */
    virtual bool slotConfirmed(uint8_t slot) = 0;
    virtual void slotRolledBack(uint8_t slot) = 0;
    /** This image, running from `slot`, to the launcher partition, read back. */
    virtual bool copyToLauncher(uint8_t slot, uint32_t partitionSize) = 0;
    /** Programs bytes of the raw table, `offset` from its start, without an
     *  erase, and reads them back. */
    virtual bool programTable(size_t offset, const uint8_t *bytes, size_t len) = 0;
};

/** Writes what differs, in Key order. */
bool writeRecord(Port &port, const Record &from, const Record &to);

/** True: handed over, restart() was called. */
bool slotBoot(Port &port, Reset reset, uint8_t self, bool dark, uint8_t rolledBack);
bool slotRequest(Port &port, uint8_t self, Cause cause, uint8_t want);
/** No restart: the caller is on its way to one, or the rail goes. */
void slotPowerOff(Port &port, uint8_t self);
void slotGoodRun(Port &port, uint8_t self);
/** There is a launcher to hand over to: in the table, and an image there. */
bool launcherPresent(Port &port);

/** Counts this start in the record; `rtcStarts` is the count that needs no
 *  NVS. A brownout is the supply's fault and not counted: with it a failing
 *  supply would send the board round between launcher and firmware, two erases
 *  each time. In a slot it is: every start there copies the launcher again.
 *  True: a firmware was started instead, restart() was called. */
bool launcherBegin(LauncherPort &port, Reset reset, uint8_t self, uint8_t rtcStarts);
struct LauncherContext {
    Reset    reset = Reset::Unknown;
    uint8_t  self = kNoSlot;
    bool     charge = false;
    bool     wdKnown = false;
    uint16_t wd = 0;
};
LauncherDecision launcherDecide(LauncherPort &port, const LauncherContext &ctx);
/** The installed launcher's menu is up: this start counts as good. */
void launcherMenuUp(LauncherPort &port);
/** This start ends on purpose, before or after the menu: soft-off, deep sleep. */
void launcherOff(LauncherPort &port);
/** False: no image to start there. */
bool launcherStart(LauncherPort &port, uint8_t slot, uint8_t self, StartBy by);

enum class Install : uint8_t { Done, NoTable, CopyFailed, RecordFailed };
/** A launcher that runs from `self` and has confirmed itself becomes the
 *  installed copy. Done: restart() was called. */
Install launcherInstallSelf(LauncherPort &port, uint8_t self);

}  // namespace boot_handover
