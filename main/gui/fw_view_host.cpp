#ifdef USE_LVGL

#include "fw_view_host.h"

#include "fw_flow_overlay.h"
#include "net_mode.h"
#include "wifi_fallback.h"

static_assert(static_cast<int>(crosspad_gui::kFwNetTabStore) == NET_TAB_STORE &&
                  static_cast<int>(crosspad_gui::kFwNetTabUpdates) == NET_TAB_UPDATES &&
                  static_cast<int>(crosspad_gui::kFwNetTabCount) == NET_TAB_COUNT,
              "the views name network mode's tabs as it does");

static void offer(crosspad_gui::FwNetTab tab, lv_group_t * group) {
    wifi_fallback_offer(static_cast<net_tab_t>(tab), group);
}

const FwViewHost kFwViewHost = {
    .flowActive = fw_flow_active,
    .flowInstallAndRestart = fw_flow_install_and_restart,
    .flowSwitchAndRestart = fw_flow_switch_and_restart,
    .networkMode = net_mode_active,
    .offerNetworkMode = offer,
};

#endif // USE_LVGL
