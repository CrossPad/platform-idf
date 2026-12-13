#include "usb_keyboard.h"

#include <atomic>

#include "CrosspadPlatform.hpp"
#include "crosspad/protocol/Stm32MessageHandler.hpp"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "indev/encoder_hil.h"
#include "lv_async_safe.h"
#include "lvgl.h"

namespace {

/* Long enough for the encoder indev to read the press at least once. */
constexpr uint32_t kPressMs = 60;

QueueHandle_t          s_queue = nullptr;
std::atomic<bool>      s_drainPending{false};
std::atomic<uint32_t>  s_keys{0};
std::atomic<uint16_t>  s_last{0};
std::atomic<bool>      s_inText{false};

/* How often the focus is looked at for usb_keyboard_in_text(): a key pressed
 * right after the focus moved may still go by the old answer. */
constexpr uint32_t kFocusPollMs = 30;

/* The text area a key types into: the focused on-screen keyboard's, or the
 * focused text area itself. */
lv_obj_t *text_target(lv_obj_t *focused, lv_obj_t **kb)
{
    *kb = nullptr;
    if (!focused) return nullptr;
    if (lv_obj_check_type(focused, &lv_keyboard_class)) {
        *kb = focused;
        return lv_keyboard_get_textarea(focused);
    }
    return lv_obj_check_type(focused, &lv_textarea_class) ? focused : nullptr;
}

/* What the on-screen keyboard's OK key does (lv_keyboard_def_event_cb). */
void ready(lv_obj_t *kb, lv_obj_t *ta)
{
    if (kb && lv_obj_send_event(kb, LV_EVENT_READY, nullptr) != LV_RESULT_OK) return;
    lv_obj_send_event(ta, LV_EVENT_READY, nullptr);
}

bool type(lv_obj_t *kb, lv_obj_t *ta, uint16_t code)
{
    switch (code) {
    case LV_KEY_ENTER:     ready(kb, ta); return true;
    case LV_KEY_BACKSPACE: lv_textarea_delete_char(ta); return true;
    case LV_KEY_DEL:       lv_textarea_delete_char_forward(ta); return true;
    case LV_KEY_LEFT:      lv_textarea_cursor_left(ta); return true;
    case LV_KEY_RIGHT:     lv_textarea_cursor_right(ta); return true;
    case LV_KEY_HOME:      lv_textarea_set_cursor_pos(ta, 0); return true;
    case LV_KEY_END:       lv_textarea_set_cursor_pos(ta, LV_TEXTAREA_CURSOR_LAST); return true;
    default: break;
    }
    if (code < 0x20) return false;   /* Up, Down, Tab: the encoder's */
    lv_textarea_add_char(ta, code);
    return true;
}

void navigate(uint16_t code)
{
    switch (code) {
    case LV_KEY_NEXT: case LV_KEY_DOWN: case LV_KEY_RIGHT:
        encoderTop_hil_diff().fetch_add(1);
        break;
    case LV_KEY_PREV: case LV_KEY_UP: case LV_KEY_LEFT:
        encoderTop_hil_diff().fetch_sub(1);
        break;
    case LV_KEY_ENTER:
        encoderTop_hil_press_until().store(lv_tick_get() + kPressMs);
        break;
    default:
        break;
    }
}

void drain(void *)
{
    s_drainPending.store(false, std::memory_order_release);
    lv_indev_t *nav = crosspad_gui::getGuiPlatform().getNavigationEncoder();
    uint16_t code;
    while (xQueueReceive(s_queue, &code, 0) == pdTRUE) {
        lv_group_t *g = nav ? lv_indev_get_group(nav) : nullptr;
        lv_obj_t *kb;
        lv_obj_t *ta = text_target(g ? lv_group_get_focused(g) : nullptr, &kb);
        if (ta && type(kb, ta, code)) continue;
        navigate(code);
    }
}

lv_obj_t *focused_text()
{
    /* The timer starts before crosspad-gui's bootstrap registers the platform. */
    crosspad_gui::IGuiPlatform *gui = crosspad_gui::guiPlatformOrNull();
    lv_indev_t *nav = gui ? gui->getNavigationEncoder() : nullptr;
    lv_group_t *g = nav ? lv_indev_get_group(nav) : nullptr;
    lv_obj_t *kb;
    return text_target(g ? lv_group_get_focused(g) : nullptr, &kb);
}

void poll_focus(lv_timer_t *)
{
    s_inText.store(focused_text() != nullptr, std::memory_order_relaxed);
}

void start_focus_poll(void *)
{
    lv_timer_create(poll_focus, kFocusPollMs, nullptr);
}

void on_key(uint16_t code)
{
    s_keys.fetch_add(1, std::memory_order_relaxed);
    s_last.store(code, std::memory_order_relaxed);
    if (xQueueSend(s_queue, &code, 0) != pdTRUE) return;   /* 32 behind: the LVGL thread is stuck */
    if (!s_drainPending.exchange(true, std::memory_order_acq_rel)) lv_async_call_locked(drain, nullptr);
}

} // namespace

void usb_keyboard_init(void)
{
    s_queue = xQueueCreate(32, sizeof(uint16_t));
    crosspad::getStm32MessageHandler().setKeyCallback(on_key);
    lv_async_call_locked(start_focus_poll, nullptr);
}

bool usb_keyboard_in_text(void) { return s_inText.load(std::memory_order_relaxed); }

uint32_t usb_keyboard_keys(void) { return s_keys.load(std::memory_order_relaxed); }
uint16_t usb_keyboard_last(void) { return s_last.load(std::memory_order_relaxed); }
