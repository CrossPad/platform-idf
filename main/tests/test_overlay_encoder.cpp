// SPDX-License-Identifier: GPL-3.0-or-later
// Who the encoder belongs to while the firmware's own full-screen windows
// (firmware flow, account pairing, scan list) open and close over each other
// and over crosspad-gui's dialogs, on a real headless LVGL.
#include <catch2/catch_test_macros.hpp>

#include "acct_pair_overlay.h"
#include "cp_account.h"
#include "cp_remote.h"
#include "crosspad-gui/components/ui_modal.h"
#include "crosspad-gui/components/ui_toast.h"
#include "crosspad/net/WifiTypes.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "esp_err.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "fw_flow_overlay.h"
#include "fw_slots.h"
#include "gui_test_platform.h"
#include "wifi_creds.h"
#include "wifi_fallback.h"
#include "wifi_link.h"
#include "wifi_page.h"
#include "wifi_ping.h"

#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

// ── The rest of the firmware, as far as these windows ask it ─────────────

namespace {
std::vector<std::pair<TaskFunction_t, void*>> s_tasks;   ///< started, not run yet
cpa_pair_t s_pair = CPA_IDLE;

void run_tasks()
{
    for (auto& t : std::exchange(s_tasks, {})) t.first(t.second);
}
} // namespace

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char*, uint32_t, void* arg, UBaseType_t, TaskHandle_t*,
                                   BaseType_t)
{
    s_tasks.emplace_back(fn, arg);
    return pdPASS;
}
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char* name, uint32_t stack, void* arg,
                                           UBaseType_t prio, TaskHandle_t* handle, BaseType_t core, uint32_t)
{
    return xTaskCreatePinnedToCore(fn, name, stack, arg, prio, handle, core);
}
void esp_restart(void) { FAIL("the refused switch restarted the board"); }
const char* esp_err_to_name(esp_err_t) { return "?"; }

void fw_slots_get(FwSlotInfo out[2])
{
    out[0] = FwSlotInfo{};
    out[1] = FwSlotInfo{};
    out[0].label = 'A';
    out[1].label = 'B';
    out[0].running = true;
}
bool fw_install_start(const char*, bool, const char**) { return false; }
FwInstallStatus fw_install_status(void) { return {}; }
void fw_slot_clear_rollback(char) {}
bool fw_switch_request(const char** error)
{
    *error = "other slot is empty";
    return false;
}

bool cp_account_linked(void) { return s_pair == CPA_LINKED; }
void cp_account_name(char* out, size_t n) { std::snprintf(out, n, "player"); }
bool cp_account_notice(void) { return false; }
bool cp_account_pair_start(char*, size_t)
{
    s_pair = CPA_CODE;
    return true;
}
void cp_account_pair_cancel(void) {}
cpa_pair_t cp_account_pair_state(void) { return s_pair; }
void cp_account_pair_code(char* out, size_t n) { std::snprintf(out, n, "123456"); }
uint32_t cp_account_pair_left_s(void) { return 600; }
void cp_account_pair_error(char* out, size_t n) { std::snprintf(out, n, "http"); }
bool cp_account_unlink(void) { return true; }

bool wifi_link_acquire(const char*) { return true; }
void wifi_link_release(void) {}
uint8_t wifi_link_state(void) { return static_cast<uint8_t>(crosspad::WifiLinkState::Off); }
uint8_t wifi_link_fail(void) { return static_cast<uint8_t>(crosspad::WifiFail::None); }
bool wifi_link_info(char*, size_t, int8_t*, uint32_t*) { return false; }
void wifi_link_connect_candidate(const char*, const char*) {}
void wifi_link_enable_changed(void) {}
const char* wifi_link_auth_name(uint8_t) { return "WPA2"; }
int wifi_link_scan(wifi_ap_t* out, int)
{
    out[0] = wifi_ap_t{"studio", -50, 3};
    return 1;
}
void wifi_creds_snapshot(crosspad::WifiNetworkList& out) { out = {}; }
bool wifi_creds_forget(const char*) { return true; }
int wifi_ping(uint32_t*, int*) { return 200; }
void wifi_fallback_offer(net_tab_t, lv_group_t*) {}
bool cp_remote_wanted(void) { return false; }
void cp_remote_retry_now(void) {}
const char* cp_remote_state_name(void) { return "off"; }

// ─────────────────────────────────────────────────────────────────────────

namespace {

lv_group_t* encoder_on(guitest::GuiFixture& f) { return lv_indev_get_group(f.gui.encoder); }

/// Press what the encoder is on, as its own click would.
void press(guitest::GuiFixture& f)
{
    lv_obj_t* focused = lv_group_get_focused(encoder_on(f));
    REQUIRE(focused != nullptr);
    lv_obj_send_event(focused, LV_EVENT_CLICKED, nullptr);
}

void pass(guitest::GuiFixture& f, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 50) f.advance(50);
}

/// The button with this text, wherever it is.
lv_obj_t* find_button(lv_obj_t* in, const char* text)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(in); ++i) {
        lv_obj_t* o = lv_obj_get_child(in, i);
        if (lv_obj_check_type(o, &lv_label_class) && !std::strcmp(lv_label_get_text(o), text)) return in;
        if (lv_obj_t* b = find_button(o, text)) return b;
    }
    return nullptr;
}

void on_switch(bool yes, void*)
{
    if (yes) REQUIRE(fw_flow_switch_and_restart(true));
}

} // namespace

TEST_CASE("a refused switch, asked for in a dialog, leaves the app its encoder", "[overlay]")
{
    guitest::GuiFixture f;
    ui_modal_confirm("Main firmware", "Restart into the main firmware?", "Restart", "Cancel", on_switch, nullptr,
                     nullptr);
    press(f);
    REQUIRE(fw_flow_active());
    CHECK(lv_group_get_obj_count(encoder_on(f)) == 0);   // nothing under the overlay answers it
    run_tasks();
    pass(f, 5000);   // the verdict stays up for 3.5 s

    CHECK_FALSE(fw_flow_active());
    CHECK(encoder_on(f) == f.group);
}

TEST_CASE("pairing that ends under a dialog leaves the dialog the encoder", "[overlay]")
{
    guitest::GuiFixture f;
    s_pair = CPA_CODE;
    acct_pair_overlay_open();
    pass(f, 100);
    REQUIRE(acct_pair_overlay_is_open());
    ui_modal_confirm("USB serial mode?", nullptr, "Allow", "Deny", nullptr, nullptr, nullptr);
    lv_group_t* dialog = encoder_on(f);

    s_pair = CPA_LINKED;
    pass(f, 500);
    REQUIRE_FALSE(acct_pair_overlay_is_open());
    CHECK(encoder_on(f) == dialog);

    if (encoder_on(f) == dialog) press(f);
    pass(f, 100);
    CHECK(encoder_on(f) == f.group);
    ui_toast_dismiss();   // "Linked to player"
}

TEST_CASE("a scan list that came up over the pairing gives the encoder back to the page", "[overlay]")
{
    guitest::GuiFixture f;
    s_pair = CPA_IDLE;
    const wifi_page_opts_t opts = {false, false};
    wifi_page_build(f.screen, f.group, &opts);
    lv_obj_send_event(find_button(f.screen, "Scan"), LV_EVENT_CLICKED, nullptr);
    lv_obj_send_event(find_button(f.screen, "Link"), LV_EVENT_CLICKED, nullptr);
    pass(f, 100);
    REQUIRE(acct_pair_overlay_is_open());

    run_tasks();   // the scan answers
    pass(f, 1000);
    lv_obj_t* close = find_button(lv_layer_top(), "Close");
    REQUIRE(close != nullptr);
    lv_group_t* list = lv_obj_get_group(close);
    CHECK(encoder_on(f) == list);

    s_pair = CPA_LINKED;
    pass(f, 1000);
    REQUIRE_FALSE(acct_pair_overlay_is_open());
    CHECK(encoder_on(f) == list);

    lv_obj_send_event(close, LV_EVENT_CLICKED, nullptr);
    pass(f, 100);
    CHECK(encoder_on(f) == f.group);
    ui_toast_dismiss();
}
