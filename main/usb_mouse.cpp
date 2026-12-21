#include "usb_mouse.h"

#include <atomic>

#include "CrosspadPlatform.hpp"
#include "crosspad/protocol/Stm32MessageHandler.hpp"
#include "crosspad/protocol/SysExProtocol.h"
#include "crosspad-gui/components/ui_toast.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "indev/encoder_hil.h"
#include "lv_async_safe.h"
#include "lvgl.h"
#include "touch_trace.h"
#include "usb_host_audio.h"

static const char *TAG = "usb_mouse";

namespace {

/* No frame for this long and the mouse is taken as gone: the STM sends one a
 * second while attached, and its detach frame can be lost with a UART overflow. */
constexpr int64_t  kStaleUs = 2500000;
constexpr uint32_t kTickMs  = 10;
/* The middle button holds the encoder's switch: a press lasts at least this
 * long, so the encoder indev reads it however short the click. */
constexpr uint32_t kMiddleMinMs = 60;

/* Written by the UART task, read by the LVGL timer:
 * bit 31 attached | bit 30 left | bits 29..15 x | bits 14..0 y; the middle
 * button alone, so a frame's two buttons are never read apart. */
std::atomic<uint32_t> s_state{0};
std::atomic<bool>     s_middle{false};
std::atomic<int64_t>  s_lastUs{0};
std::atomic<uint32_t> s_frames{0};
std::atomic<bool>     s_timerWanted{false};

lv_timer_t *s_timer  = nullptr;
lv_obj_t   *s_cursor = nullptr;
bool        s_down   = false;
bool        s_midDown = false;

/* An arrow, tip at (0,0): X outline, . fill. */
constexpr int kW = 12, kH = 20;
const char *const kArrow[kH] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ",
    "X....X      ", "X.....X     ", "X......X    ", "X.......X   ", "X........X  ",
    "X.........X ", "X..........X", "X......XXXXX", "X...X..X    ", "X..XX..X    ",
    "X.X  X..X   ", "XX   X..X   ", "X     X..X  ", "      X..X  ", "       XX   ",
};
EXT_RAM_BSS_ATTR uint32_t s_px[kW * kH];
lv_image_dsc_t s_img;

lv_obj_t *cursor()
{
    if (s_cursor) return s_cursor;
    for (int y = 0; y < kH; y++) {
        for (int x = 0; x < kW; x++) {
            const char c = kArrow[y][x];
            s_px[y * kW + x] = c == 'X' ? 0xFF000000u : (c == '.' ? 0xFFFFFFFFu : 0u);
        }
    }
    s_img.header.magic  = LV_IMAGE_HEADER_MAGIC;
    s_img.header.cf     = LV_COLOR_FORMAT_ARGB8888;
    s_img.header.w      = kW;
    s_img.header.h      = kH;
    s_img.header.stride = kW * 4;
    s_img.data_size     = sizeof(s_px);
    s_img.data          = (const uint8_t *)s_px;
    s_cursor = lv_image_create(lv_layer_sys());
    lv_image_set_src(s_cursor, &s_img);
    /* Drawn over everything, hit by nothing: the contact goes to what is under it. */
    lv_obj_remove_flag(s_cursor, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_cursor, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_flag(s_cursor, LV_OBJ_FLAG_HIDDEN);
    return s_cursor;
}

void tick(lv_timer_t *)
{
    const uint32_t v = s_state.load(std::memory_order_acquire);
    const bool stale = esp_timer_get_time() - s_lastUs.load(std::memory_order_relaxed) > kStaleUs;
    const bool attached = (v >> 31) && !stale;
    const int x = (v >> 15) & 0x7FFF, y = v & 0x7FFF;
    const bool left = attached && ((v >> 30) & 1u);

    lv_obj_t *c = cursor();
    if (attached) {
        lv_obj_set_pos(c, x, y);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(c);
    }
    /* Read every tick while down, as the panel's interrupt would: a long
     * press needs samples while the finger stays still. */
    if (left || s_down) touch_trace_pointer(left, x, y);
    s_down = left;

    const bool middle = attached && s_middle.load(std::memory_order_relaxed);
    if (middle) {
        const uint32_t until = lv_tick_get() + (s_midDown ? 2 * kTickMs : kMiddleMinMs);
        auto &held = encoderTop_hil_press_until();
        if ((int32_t)(until - held.load()) > 0) held.store(until);
    }
    s_midDown = middle;

    if (!attached) {
        lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
        lv_timer_delete(s_timer);
        s_timer = nullptr;
        s_timerWanted.store(false, std::memory_order_release);
        ESP_LOGI(TAG, "mouse gone");
    }
}

void start_timer(void *)
{
    if (!s_timer) s_timer = lv_timer_create(tick, kTickMs, nullptr);
}

void on_mouse(bool attached, bool left, bool middle, uint16_t x, uint16_t y)
{
    s_frames.fetch_add(1, std::memory_order_relaxed);
    s_middle.store(middle, std::memory_order_relaxed);
    s_state.store((attached ? 1u << 31 : 0u) | (left ? 1u << 30 : 0u) |
                  ((uint32_t)(x & 0x7FFF) << 15) | (y & 0x7FFF), std::memory_order_release);
    s_lastUs.store(esp_timer_get_time(), std::memory_order_relaxed);
    if (attached && !s_timerWanted.exchange(true)) {
        ESP_LOGI(TAG, "mouse attached");
        lv_async_call_locked(start_timer, nullptr);
    }
}

void on_notice(uint8_t code)
{
    if (code == CROSSPAD_USB_HOST_NOTICE_ESP_ON || code == CROSSPAD_USB_HOST_NOTICE_ESP_OFF) {
        usb_host_audio_request(code == CROSSPAD_USB_HOST_NOTICE_ESP_ON);
        return;
    }
    if (code != CROSSPAD_USB_HOST_NOTICE_AUDIO) return;
    ESP_LOGW(TAG, "audio device on the STM port");
    lv_async_call_locked([](void *) {
        ui_toast_show("USB audio is not supported on this port", 4000, UI_TOAST_WARNING);
    }, nullptr);
}

} // namespace

void usb_mouse_init(void)
{
    auto &h = crosspad::getStm32MessageHandler();
    h.setMouseCallback(on_mouse);
    h.setUsbHostNoticeCallback(on_notice);
}

UsbMouseState usb_mouse_state(void)
{
    const uint32_t v = s_state.load(std::memory_order_acquire);
    const bool stale = esp_timer_get_time() - s_lastUs.load(std::memory_order_relaxed) > kStaleUs;
    return UsbMouseState{(v >> 31) && !stale, ((v >> 30) & 1u) != 0,
                         s_middle.load(std::memory_order_relaxed),
                         (uint16_t)((v >> 15) & 0x7FFF), (uint16_t)(v & 0x7FFF),
                         s_frames.load(std::memory_order_relaxed)};
}
