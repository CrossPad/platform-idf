// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file nets.hpp
 * @brief The Wi-Fi page's networks from a scan, the saved list and the link,
 *        and the answer to "join this one". No LVGL, no radio:
 *        main/tests/test_launcher_nets.cpp.
 */

#include <stddef.h>
#include <stdint.h>

#include "crosspad-gui/launcher/launcher_net.h"
#include "crosspad/net/WifiNetworkList.hpp"
#include "crosspad/net/WifiTypes.hpp"
#include "wifi_link.h"

namespace launcher {

constexpr size_t kNetsMax = WIFI_LINK_SCAN_MAX + crosspad::WifiNetworkList::kMax + 1;

/// Why the link failed, in the page's words (short: LauncherNet::why).
const char* wifiFailWords(crosspad::WifiFail fail);

/// Follows one join from the tap to its answer. The link's state is read a few
/// times a second and is still the one from before for the first of them.
class NetAsk {
public:
    void ask(const char* ssid, uint32_t nowMs);
    /// @p ssid: the link's network, "" for none.
    void poll(crosspad::WifiLinkState state, const char* ssid, crosspad::WifiFail fail, uint32_t nowMs);
    /// A person let go of it, or forgot it.
    void drop() { wanted_[0] = failed_[0] = '\0'; }

    const char* wanted() const { return wanted_; }   ///< "" once there is an answer
    const char* failed() const { return failed_; }   ///< the network of the last answer, when it was no
    crosspad::WifiFail why() const { return why_; }

    /// A Failed that comes without a Connecting before it (the radio had no
    /// memory to start) is an answer after this long.
    static constexpr uint32_t kRefusedMs = 3000;
    static constexpr uint32_t kGiveUpMs = 60000;

private:
    void answer(crosspad::WifiFail why);

    char wanted_[33] = {};
    char failed_[33] = {};
    crosspad::WifiFail why_ = crosspad::WifiFail::None;
    uint32_t since_ = 0;
    bool busy_ = false;   ///< the link was seen at work since ask()
};

struct NetsInput {
    const wifi_ap_t* aps = nullptr;   ///< the last scan's, strongest first
    size_t apCount = 0;
    const crosspad::WifiNetworkList* saved = nullptr;
    crosspad::WifiLinkState state = crosspad::WifiLinkState::Off;
    const char* ssid = "";            ///< the link's
    const NetAsk* ask = nullptr;
};

/// The one in use first, then as scanned, then saved ones out of reach.
size_t netsBuild(const NetsInput& in, crosspad_gui::LauncherNet* out, size_t cap);

} // namespace launcher
