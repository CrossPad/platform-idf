// SPDX-License-Identifier: GPL-3.0-or-later
#include "nets.hpp"

#include <stdio.h>
#include <string.h>

using crosspad::WifiFail;
using crosspad::WifiLinkState;
using crosspad_gui::LauncherNet;
using crosspad_gui::LauncherNetState;

namespace launcher {

static constexpr uint8_t kAuthOpen = 0;   // wifi_auth_mode_t's WIFI_AUTH_OPEN

const char* wifiFailWords(WifiFail fail) {
    switch (fail) {
        case WifiFail::Auth:           return "wrong password";
        case WifiFail::NoNetwork:      return "network not found";
        case WifiFail::Lost:           return "connection lost";
        case WifiFail::NoMem:          return "not enough memory";
        case WifiFail::Disabled:       return "Wi-Fi is off";
        case WifiFail::TransferMode:
        case WifiFail::NotNetworkMode: return "not available now";
        case WifiFail::None:
        case WifiFail::Timeout:        return "no answer";
    }
    return "no answer";
}

void NetAsk::ask(const char* ssid, uint32_t nowMs) {
    snprintf(wanted_, sizeof(wanted_), "%s", ssid);
    failed_[0] = '\0';
    since_ = nowMs;
    busy_ = false;
}

void NetAsk::answer(WifiFail why) {
    memcpy(failed_, wanted_, sizeof(failed_));
    wanted_[0] = '\0';
    why_ = why;
}

void NetAsk::poll(WifiLinkState state, const char* ssid, WifiFail fail, uint32_t nowMs) {
    const bool up = state == WifiLinkState::Up;
    if (up && !strcmp(ssid, failed_)) failed_[0] = '\0';
    if (!wanted_[0]) {
        // It tries the saved ones by itself; the last of them is the one it names.
        if (state == WifiLinkState::Failed && ssid[0]) {
            snprintf(failed_, sizeof(failed_), "%s", ssid);
            why_ = fail;
        }
        return;
    }
    if (up && !strcmp(ssid, wanted_)) {
        wanted_[0] = '\0';
        return;
    }
    if (state == WifiLinkState::Starting || state == WifiLinkState::Connecting) busy_ = true;
    const uint32_t waited = nowMs - since_;
    if (state == WifiLinkState::Failed && (busy_ || waited >= kRefusedMs)) answer(fail);
    else if (state == WifiLinkState::Off && busy_) wanted_[0] = '\0';
    else if (waited >= kGiveUpMs) answer(WifiFail::Timeout);
}

size_t netsBuild(const NetsInput& in, LauncherNet* out, size_t cap) {
    const char* wanted = in.ask ? in.ask->wanted() : "";
    const char* failed = in.ask ? in.ask->failed() : "";
    const bool up = in.state == WifiLinkState::Up;
    const bool busy = in.state == WifiLinkState::Starting || in.state == WifiLinkState::Connecting;
    const char* used = wanted[0] ? wanted : up || busy ? in.ssid : "";

    size_t n = 0;
    auto add = [&](const char* ssid, bool open) {
        if (!ssid[0] || n == cap) return;
        for (size_t i = 0; i < n; ++i)
            if (!strcmp(out[i].ssid, ssid)) {
                out[i].open |= open;
                return;
            }
        LauncherNet& net = out[n++];
        net = {};
        snprintf(net.ssid, sizeof(net.ssid), "%s", ssid);
        net.open = open;
        net.kept = in.saved && in.saved->find(ssid) >= 0;
        if (!strcmp(ssid, used)) {
            net.state = up && !wanted[0] ? LauncherNetState::Connected : LauncherNetState::Connecting;
        } else if (!strcmp(ssid, failed)) {
            net.state = in.ask->why() == WifiFail::Auth ? LauncherNetState::WrongPassword : LauncherNetState::Failed;
            snprintf(net.why, sizeof(net.why), "%s", wifiFailWords(in.ask->why()));
        } else {
            net.state = net.kept ? LauncherNetState::Saved : LauncherNetState::New;
        }
    };
    add(used, false);
    for (size_t i = 0; i < in.apCount; ++i) add(in.aps[i].ssid, in.aps[i].auth == kAuthOpen);
    for (size_t i = 0; in.saved && i < in.saved->size(); ++i) {
        const crosspad::WifiNetwork& s = in.saved->at(i);
        add(s.ssid, !s.pass[0]);
    }
    return n;
}

} // namespace launcher
