/**
 * @file ble_control_prompt.cpp
 * @brief The Bluetooth control question — see ble_control_prompt.h.
 *
 * Unlike the USB serial prompt this one comes from a radio, unasked for by
 * anyone at the device, so the encoder starts on Deny.
 */
#include "ble_control_prompt.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "ble_control_prompt";

using crosspad::BleControlGate;
using State = BleControlGate::State;
using Answer = BleControlGate::Answer;

static BleControlGate s_gate;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

#ifdef USE_LVGL

#include "lvgl.h"
#include "lv_async_safe.h"
#include "BleCompanion.hpp"
#include "crosspad-gui/components/ui_modal.h"
#include "CrosspadPlatform.hpp"
#include "crosspad/status/CrosspadStatus.hpp"
#include <atomic>

extern crosspad::CrosspadStatus status;

/* A browser drops the link after 15 s without a reply: the refusal has to
 * reach it before that. */
static constexpr uint32_t kPromptTimeoutMs = 13000;
static constexpr uint32_t kWatchMs = 200;

static const ui_modal_button_t kButtons[] = {
    {"Allow", UI_MODAL_BUTTON_NORMAL},
    {"Deny", UI_MODAL_BUTTON_PRIMARY},
};
static constexpr int kAllow = 0;
static constexpr int kDeny = 1;

static std::atomic<bool> s_up{false};
/* LVGL thread only. */
static lv_obj_t *s_overlay = nullptr;
static lv_timer_t *s_watch = nullptr;
static uint32_t s_connection = 0;
static uint32_t s_shownAtMs = 0;
static bool s_withdrawn = false;

static void settle(uint32_t connection, Answer answer)
{
    s_gate.answer(connection, answer, now_ms());
    crosspad::bleCompanionWake();
}

static void choice_cb(int index, void *)
{
    if (s_watch) { lv_timer_delete(s_watch); s_watch = nullptr; }
    s_overlay = nullptr;
    s_up = false;
    const Answer answer = s_withdrawn ? Answer::None : index == kAllow ? Answer::Allow : Answer::Deny;
    ESP_LOGI(TAG, "Bluetooth control %s",
             answer == Answer::Allow ? "allowed" : answer == Answer::Deny ? "denied" : "not answered");
    settle(s_connection, answer);
}

static void withdraw(void)
{
    s_withdrawn = true;
    ui_modal_confirm_dismiss(s_overlay, false);
}

static void watch_cb(lv_timer_t *)
{
    if (crosspad::bleCompanionConnection() != s_connection || now_ms() - s_shownAtMs >= kPromptTimeoutMs) withdraw();
}

static void show(void *arg)
{
    const uint32_t connection = (uint32_t)(uintptr_t)arg;
    if (s_overlay) withdraw();  // the previous peer's question
    if (!status.isGuiInitialised) {
        ESP_LOGW(TAG, "Bluetooth control asked for before the launcher is up; refused");
        settle(connection, Answer::None);
        return;
    }
    s_connection = connection;
    s_shownAtMs = now_ms();
    s_withdrawn = false;
    s_overlay = ui_modal_choice("Bluetooth control?",
                                "A Bluetooth device asks to control this "
                                "CrossPad. Allow only a device you trust.",
                                kButtons, sizeof(kButtons) / sizeof(kButtons[0]), kDeny,
                                choice_cb, nullptr, nullptr);
    if (!s_overlay) { settle(connection, Answer::None); return; }
    s_up = true;
    s_watch = lv_timer_create(watch_cb, kWatchMs, nullptr);
}

State ble_control_prompt_ask(uint32_t connection)
{
    const State state = s_gate.request(connection, now_ms());
    if (state != State::Ask) return state;
    lv_async_call_locked(show, (void *)(uintptr_t)connection);
    return State::Waiting;
}

bool ble_control_prompt_active(void) { return s_up.load(); }

#else  /* !USE_LVGL: nothing to ask on, so nothing is granted */

State ble_control_prompt_ask(uint32_t connection)
{
    if (s_gate.request(connection, now_ms()) == State::Ask) {
        ESP_LOGW(TAG, "Bluetooth control asked for, no display to confirm on; refused");
        s_gate.answer(connection, Answer::None, now_ms());
    }
    return s_gate.request(connection, now_ms());
}

bool ble_control_prompt_active(void) { return false; }

#endif
