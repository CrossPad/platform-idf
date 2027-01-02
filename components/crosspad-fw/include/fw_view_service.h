// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file fw_view_service.h
 * @brief Registers this board's IFwViewService with crosspad-gui, whose
 *        Firmware views (the Firmware app, the network-mode screen) run on it.
 */

#include "crosspad-gui/fw/IFwViewService.h"

/** What the views do that is the firmware's own: every hook is set, all on the
 *  LVGL thread. IFwViewService says what each one means. */
struct FwViewHost {
    bool (*flowActive)();
    bool (*flowInstallAndRestart)(const char* pkg, bool allowUnknownBuild);
    bool (*flowSwitchAndRestart)(bool clearRollback);
    bool (*networkMode)();
    void (*offerNetworkMode)(crosspad_gui::FwNetTab tab, lv_group_t* group);
};

/** Once, after crosspad_gui::bootstrap(), before any view is built. `host` stays. */
void fw_view_service_install(const FwViewHost& host);
