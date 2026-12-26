#include "wifi_ui.h"

#include <atomic>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "NvsSettingsStore.hpp"
#include "crosspad-gui/launcher/launcher_net.h"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "home.h"
#include "nets.hpp"
#include "wifi_creds.h"
#include "wifi_link.h"

using crosspad::WifiFail;
using crosspad::WifiLinkState;
using crosspad_gui::LauncherNet;

static constexpr uint32_t kScanStack = 4096;   // it waits for the control task: PSRAM will do

/* The page's lists live in PSRAM: internal RAM is what Wi-Fi runs short of. */
EXT_RAM_BSS_ATTR static wifi_ap_t s_aps[WIFI_LINK_SCAN_MAX];
EXT_RAM_BSS_ATTR static wifi_ap_t s_scanned[WIFI_LINK_SCAN_MAX];   // the scan task's, until s_scanDone
EXT_RAM_BSS_ATTR static LauncherNet s_nets[launcher::kNetsMax];
EXT_RAM_BSS_ATTR static crosspad::WifiNetworkList s_saved;         // holds passwords: cleared after each use
static char s_network[33];
static size_t s_apCount;
static int s_scannedCount;
static std::atomic<bool> s_scanDone{false};
static bool s_scanning;
static bool s_open;
static bool s_lease;
static launcher::NetAsk s_ask;

static crosspad::CrosspadSettings &settings() { return *crosspad::CrosspadSettings::getInstance(); }
static WifiLinkState link_state() { return (WifiLinkState)wifi_link_state(); }

/* A lease while the page is open: the radio is on, and joins the saved ones. */
static void lease(bool on)
{
    if (on == s_lease) return;
    if (on) {
        s_lease = wifi_link_acquire("launcher");
    } else {
        wifi_link_release();
        s_lease = false;
    }
}

static void page_update()
{
    char ssid[33];
    wifi_link_info(ssid, sizeof(ssid), nullptr, nullptr);
    s_ask.poll(link_state(), ssid, (WifiFail)wifi_link_fail(), lv_tick_get());

    wifi_creds_snapshot(s_saved);
    launcher::NetsInput in;
    in.aps = s_aps;
    in.apCount = s_apCount;
    in.saved = &s_saved;
    in.state = link_state();
    in.ssid = ssid;
    in.ask = &s_ask;
    const size_t n = launcher::netsBuild(in, s_nets, launcher::kNetsMax);
    s_saved = {};
    crosspad_gui::launcher_wifi_update({settings().wireless.enableWiFi, s_scanning, s_nets, n});
}

static void scan_task(void *)
{
    s_scannedCount = wifi_link_scan(s_scanned, WIFI_LINK_SCAN_MAX);
    s_scanDone.store(true);
    vTaskDeleteWithCaps(nullptr);
}

static void on_scan(void *)
{
    if (s_scanning || !settings().wireless.enableWiFi) return;
    s_scanning = xTaskCreatePinnedToCoreWithCaps(scan_task, "wifi_scan", kScanStack, nullptr, 2, nullptr, 1,
                                                 MALLOC_CAP_SPIRAM) == pdPASS;
    page_update();
}

static void on_allow(bool on, void *)
{
    settings().wireless.enableWiFi = on;
    /* This one value, not all of them: the rest is the firmware's that ran last. */
    NvsSettingsStore::getInstance().saveBool("cfg_wireless", "wifi", on);
    wifi_link_enable_changed();
    s_ask.drop();
    lease(on);
    if (on) on_scan(nullptr);
    page_update();
}

static void on_join(const char *ssid, const char *password, void *)
{
    lease(true);
    s_ask.ask(ssid, lv_tick_get());
    if (password) {
        wifi_link_connect_candidate(ssid, password);
    } else {
        wifi_creds_snapshot(s_saved);
        const int at = s_saved.find(ssid);
        wifi_link_connect_candidate(ssid, at >= 0 ? s_saved.at((size_t)at).pass : "");
        s_saved = {};
    }
    page_update();
}

static void on_disconnect(const char *, void *)
{
    s_ask.drop();
    lease(false);
    wifi_link_disconnect();
    page_update();
}

static void on_forget(const char *ssid, void *user)
{
    Order o{Order::Kind::Forget, 0, false, {}};
    strlcpy(o.text, ssid, sizeof(o.text));
    home_post(o);   // it writes NVS
    char current[33];
    wifi_link_info(current, sizeof(current), nullptr, nullptr);
    if (!strcmp(current, ssid) || !strcmp(s_ask.wanted(), ssid)) on_disconnect(ssid, user);
    else if (!strcmp(s_ask.failed(), ssid)) s_ask.drop();
}

static void on_closed(void *)
{
    s_open = false;
    s_ask.drop();
    lease(false);   // the radio stops 30 s later, unless a check or a download uses it
}

void wifi_ui_open()
{
    crosspad_gui::LauncherWifiHooks h;
    h.allow = on_allow;
    h.scan = on_scan;
    h.join = on_join;
    h.disconnect = on_disconnect;
    h.forget = on_forget;
    h.closed = on_closed;
    s_open = true;
    const bool on = settings().wireless.enableWiFi;
    crosspad_gui::launcher_wifi_open(h, {on, s_scanning, nullptr, 0});
    if (!on) return page_update();
    lease(true);
    on_scan(nullptr);
    page_update();
}

void wifi_ui_tick()
{
    if (s_scanDone.exchange(false)) {
        s_scanning = false;
        // A scan that failed leaves the last list; its networks may still be there.
        if (s_scannedCount >= 0) {
            memcpy(s_aps, s_scanned, sizeof(s_aps));
            s_apCount = (size_t)s_scannedCount;
        }
    }
    if (!wifi_link_info(s_network, sizeof(s_network), nullptr, nullptr)) s_network[0] = '\0';
    if (s_open) page_update();
}

bool wifi_ui_online()
{
    if (!settings().wireless.enableWiFi) return false;
    wifi_creds_snapshot(s_saved);
    const bool any = s_saved.size() > 0;
    s_saved = {};
    return any;
}

const char *wifi_ui_network() { return s_network; }
