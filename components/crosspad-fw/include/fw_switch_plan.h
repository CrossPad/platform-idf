#pragma once
#include "crosspad/fw/FwPackage.hpp"

/* Whose settings NVS holds when one firmware is started after another, for
 * fw_switch_prepare(). Free of ESP-IDF for main/tests/test_fw_switch_plan.cpp. */

struct FwSwitchPlan {
    bool save;   ///< NVS goes into `from`'s package
    bool take;   ///< `to` takes its package's settings in at its next boot
};

/* `from`: the state of the slot that ran last, `none` when there is none;
 * `same`: it is the one about to start. A slot in the state Installed holds an
 * image nothing has started since it was written there: NVS is still the
 * settings of the firmware it replaced, which must not be saved as the new
 * one's. */
inline FwSwitchPlan fw_switch_plan(bool none, bool same, crosspad::FwSlotState from) {
    const bool replaced = !none && from == crosspad::FwSlotState::Installed;
    return {!none && !same && !replaced, none || !same || replaced};
}
