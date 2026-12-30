#include "screen.h"

#include <algorithm>
#include <atomic>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "EspLedStrip.hpp"
#include "NvsSettingsStore.hpp"
#include "bsp/esp-bsp.h"
#include "bsp_worker.h"
#include "crosspad-gui/bootstrap.h"
#include "crosspad-gui/components/encoder_accel.h"
#include "crosspad-gui/components/power_button_classifier.h"
#include "crosspad-gui/components/power_gesture.h"
#include "crosspad-gui/components/touch_gesture.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad-gui/platform/touchpad_interaction.h"
#include "crosspad-gui/styles/styles.h"
#include "crosspad/midi/IMidiOutput.hpp"
#include "crosspad/pad/PadAnimator.hpp"
#include "crosspad/pad/PadLedController.hpp"
#include "crosspad/pad/PadManager.hpp"
#include "crosspad/platform/CrosspadPlatformInit.hpp"
#include "crosspad/platform/IClock.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "crosspad/status/CrosspadStatus.hpp"

#include "board.h"
#include "encoder_frames.hpp"
#include "lv_async_safe.h"
#include "stm32_hal_init.h"
#include "stm32_i2c.h"
#include "stm32_pwr_sync.h"
#include "stm32_reg_map.h"
#include "stm32_uart.h"

extern crosspad::CrosspadStatus status;

static const char *TAG = "launcher";

static constexpr uint8_t kPadToLed[16] = {12, 11, 4, 3, 13, 10, 5, 2, 14, 9, 6, 1, 15, 8, 7, 0};
static constexpr uint8_t kDimScreenPct = 8;    // LIGHT sleep, as Studio has it
static constexpr uint8_t kDimPadsDivisor = 5;

static lv_indev_t *s_encoder;
static std::atomic<int> s_steps{0};
static std::atomic<bool> s_lit{false};
static bool s_padsUp;

static uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

namespace {

struct Clock final : crosspad::IClock {
    int64_t getTimeUs() override { return esp_timer_get_time(); }
};

/* The pads are keys here: nothing is played. */
struct NoMidi final : crosspad::IMidiOutput {
    void sendNoteOn(uint8_t, uint8_t) override {}
    void sendNoteOff(uint8_t, uint8_t) override {}
};

struct GuiPlatform final : crosspad_gui::IGuiPlatform {
    crosspad_gui::HeapStats getHeapStats() override {
        return {heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_total_size(MALLOC_CAP_SPIRAM)};
    }
    uint32_t millis() override { return now_ms(); }
    const char *assetPathPrefix() override { return "/assets/"; }   // not mounted: the icons come from the card
    void delayMs(uint32_t ms) override { vTaskDelay(pdMS_TO_TICKS(ms)); }
    void sendPowerOff() override { board_send_power_off(); }
    lv_indev_t *getNavigationEncoder() override { return s_encoder; }
    void setLcdBrightness(uint8_t pct) override { stm32_hal_set_brightness(pct); }
    void postToGui(lv_async_cb_t cb, void *user) override { lv_async_call_locked(cb, user); }
    /* The STM does not see the touch panel, so its idle timer is told. */
    void onUserInteraction(crosspad_gui::InteractionEvent e) override {
        if (e == crosspad_gui::InteractionEvent::Pressed || e == crosspad_gui::InteractionEvent::LongPressedRepeat)
            stm32_i2c_write_u8(REG_CMD_USER_ACTIVITY, 1);
    }
};

} // namespace

static void light(uint8_t lcdPct, uint8_t pads)
{
    stm32_hal_set_brightness(lcdPct);
    crosspad::getPadLedController().setBrightness(pads);
}

/* ---- jobs of the worker task ---- */

static uint32_t pads_job(void *)
{
    static uint16_t s_held = 0;
    auto &pm = crosspad::getPadManager();
    uint8_t r[2];
    if (stm32_i2c_read(REG_IN_PADS_HI, r, sizeof(r)) == ESP_OK) {
        const uint16_t held = (uint16_t)(r[0] << 8 | r[1]);
        for (uint8_t i = 0; i < 16; ++i) {
            if (!((held ^ s_held) >> i & 1)) continue;
            if (held >> i & 1) pm.handlePadPress(i, 127);
            else pm.handlePadRelease(i);
        }
        s_held = held;
    }
    pm.update();
    return 0;
}

/* The button and the power state are adjacent registers. A switch-off is
 * app_main's to act on (board_power_off_pending()). */
static uint32_t power_job(void *)
{
    static crosspad_gui::PowerButtonClassifier s_classifier;
    static uint8_t s_last = 0xFF, s_applied = PWR_STATE_AWAKE;
    uint8_t r[2];
    if (stm32_i2c_read(REG_IN_BUTTONS, r, sizeof(r)) != ESP_OK) return 0;
    const uint8_t state = r[1];

    crosspad_gui::PowerButtonClassifier::Sample s;
    s.pressed = r[0] & 1;
    s.awake = state == PWR_STATE_AWAKE || state == PWR_STATE_WOKE;
    s.lightSleep = state == PWR_STATE_LIGHT;
    s.guiReady = s_lit.load();
    s.nowMs = now_ms();
    if (s_classifier.feed(s).gesture == crosspad_gui::PowerGesture::Click)
        lv_async_call_locked([](void *) { crosspad_gui::powerBack(); }, nullptr);

    const bool settled = state == s_last;   // one read could be of a change
    s_last = state;
    if (!settled || state == s_applied || !s_lit.load()) return 0;
    const auto *cfg = crosspad::CrosspadSettings::getInstance();
    if (state == PWR_STATE_LIGHT) {
        light(std::min(kDimScreenPct, cfg->LCDbrightness), cfg->RGBbrightness / kDimPadsDivisor);
    } else if (state == PWR_STATE_AWAKE || state == PWR_STATE_WOKE) {
        if (state == PWR_STATE_WOKE) stm32_pwr_sync_ack();
        light(cfg->LCDbrightness, cfg->RGBbrightness);
    }
    s_applied = state;
    return 0;
}

static std::atomic<crosspad::EspLedStrip *> s_strip{nullptr};   // the pads', once they are up

static uint32_t battery_job(void *)
{
    stm32_charger_telemetry_t t;
    if (stm32_hal_get_charger_telemetry(&t) != ESP_OK) return 0;
    if (t.soc_flags & REG_SOC_FLAG_NO_BATTERY) status.batteryPct = -1;
    else if ((t.soc_flags & REG_SOC_FLAG_VALID) && t.soc_pct <= 100) status.batteryPct = (int8_t)t.soc_pct;
    status.batteryLow = (t.soc_flags & REG_SOC_FLAG_LOW_BATTERY) != 0;
    const bool charger = (t.flags & REG_CHG_FLAG_PG) != 0;
    status.stm32.chargingStatus = charger && (t.chrg_stat == 1 || t.chrg_stat == 2);
    if (crosspad::EspLedStrip *strip = s_strip.load()) strip->setOnBattery(!charger);
    return 0;
}

/* ---- start ---- */

static void pads_start()
{
    static Clock clock;
    static NoMidi midi;
    static crosspad::EspLedStrip strip({
        .gpioPin = BSP_LED_STRIP_GPIO,
        .ledCount = BSP_LED_NUM,
        .rmtResolutionHz = 10 * 1000 * 1000,
        .useDma = true,
        .padToLedMap = kPadToLed,
        .padCount = 16,
    });
    static crosspad::PadLedController leds;
    static crosspad::PadAnimator animator;
    static crosspad::PadManager pads;
    strip.begin();

    crosspad::CrosspadPlatformConfig c;
    c.eventBus = &crosspad::getEventBus();   // services_start()'s, running already
    c.clock = &clock;
    c.ledStrip = &strip;
    c.midiOutput = &midi;
    c.padManager = &pads;
    c.padLedController = &leds;
    c.padAnimator = &animator;
    c.settings = crosspad::CrosspadSettings::getInstance();
    c.status = &status;
    leds.setBrightness(0);   // or the first paint is every pad in the controller's green
    crosspad::crosspad_platform_init(c);
    crosspad::getPlatformServices().kvStore = &NvsSettingsStore::getInstance();   // the settings are loaded
    leds.setCoalescedRefresh(true);
    s_strip = &strip;
    s_padsUp = true;
}

static void encoder_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    // The way the knob turns is against the count.
    data->enc_diff = crosspad_gui::encoder_accel_steps(indev, lv_tick_get(), -s_steps.exchange(0));
    data->state = gpio_get_level((gpio_num_t)BSP_BUTTON_2) ? LV_INDEV_STATE_RELEASED : LV_INDEV_STATE_PRESSED;
}

static void inputs_start()
{
    /* A panel whose touch controller did not come up is still a screen. */
    if (lv_indev_t *touch = bsp_display_get_input_dev()) {
        lv_indev_add_event_cb(touch, crosspad_gui::gui_touchpad_event_cb, LV_EVENT_ALL, nullptr);
        crosspad_gui::touch_gesture_attach(touch);
        bsp_touch_set_sensitivity(
            (bsp_touch_sensitivity_t)crosspad::CrosspadSettings::getInstance()->touchSensitivity);
    }
    s_encoder = lv_indev_create();
    lv_indev_set_type(s_encoder, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_read_cb(s_encoder, encoder_read);
    lv_indev_set_group(s_encoder, lv_group_create());

    stm32_register_midi_callback([](const uint8_t *data, size_t len, void *) {
        static launcher::EncoderFrames s_frames;   // the UART task's alone
        if (const int steps = s_frames.feed(data, len)) s_steps.fetch_add(steps);
    }, nullptr);
}

bool screen_start()
{
    if (!bsp_display_start()) {
        ESP_LOGE(TAG, "no display");
        return false;
    }
    stm32_hal_set_brightness(0);   // the driver's start put some light on
    pads_start();
    lv_async_safe_start();

    static GuiPlatform platform;
    crosspad_gui::bootstrap(&platform);
    lvgl_port_lock(0);
    inputs_start();
    initStyles();
    lvgl_port_unlock();

    pads_job(nullptr);   // what is held now is known before the home opens
    bsp_worker_add("pads", 10, pads_job, nullptr);
    bsp_worker_add("power", 40, power_job, nullptr);
    bsp_worker_add("battery", 1000, battery_job, nullptr);
    lvgl_port_resume();
    return true;
}

void screen_light(bool on)
{
    const auto *cfg = crosspad::CrosspadSettings::getInstance();
    s_lit = on;
    if (!on) screen_pads_dark();
    stm32_hal_set_brightness(on ? cfg->LCDbrightness : 0);
    if (on) crosspad::getPadLedController().setBrightness(cfg->RGBbrightness);
}

void screen_pads_dark()
{
    if (!s_padsUp) return;
    crosspad::getPadAnimator().stopAll();
    crosspad::getPadLedController().setBrightness(0);
    auto &strip = crosspad::getLedStrip();
    strip.lock();
    for (uint16_t i = 0; i < strip.getPixelCount(); ++i) strip.setPixel(i, crosspad::RgbColor(0, 0, 0));
    strip.refresh();
    strip.unlock();
}

uint32_t screen_stack_free()
{
    const TaskHandle_t t = xTaskGetHandle("taskLVGL");
    return t ? uxTaskGetStackHighWaterMark(t) : 0;
}
