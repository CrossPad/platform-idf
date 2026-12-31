#pragma once

/* What a slot with no record in the registry holds, read from the partition
 * itself. The registry lives in NVS and the images do not: Settings → System
 * → Factory Reset erases the first and keeps the second, and so does a UART
 * flash that leaves NVS blank. Free of ESP includes for main/tests. */

#include "crosspad/fw/FwPackage.hpp"

struct FwSlotEvidence {
    bool running;        ///< this slot is the one executing
    bool pendingVerify;  ///< otadata: on its trial boot
    bool imageValid;     ///< a whole app image, checksum and hash included
    bool markedBad;      ///< otadata: INVALID or ABORTED
};

inline crosspad::FwSlotState fw_slot_state_without_record(const FwSlotEvidence &e)
{
    using crosspad::FwSlotState;
    if (e.running) return e.pendingVerify ? FwSlotState::Trial : FwSlotState::Confirmed;
    /* Installed, not Confirmed: nothing here says this device ever ran it,
     * so the first switch into it is a trial with the way back kept. */
    if (e.imageValid && !e.markedBad) return FwSlotState::Installed;
    return FwSlotState::Empty;
}
