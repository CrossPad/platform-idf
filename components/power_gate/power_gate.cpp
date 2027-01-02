#include "power_gate.h"

#include <atomic>

#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "ulp_riscv.h"

#include "bsp/esp-bsp.h"
#include "stm32_i2c.h"
#include "stm32_pwr_sync.h"
#include "stm32_reg_map.h"

static const char *TAG = "power_gate";

/* A STOP1 wake powers the ESP on the first power-button edge; hold the boot
 * until the button stays down long enough to make the wake intentional.
 * Separate from REG_CTL_LONG_PRESS, which is the already-awake action. */
static constexpr uint32_t WAKE_HOLD_MS = 1500;
static constexpr uint32_t WAKE_RELEASE_DEBOUNCE_MS = 40;

static constexpr const char *SOFTOFF_NVS_NAMESPACE = "power";
static constexpr const char *SOFTOFF_NVS_KEY = "softoff";

static const PowerGateHooks *s_hooks;
static bool s_wake_hold_qualified = false;
static std::atomic<bool> s_esp_softoff_started{false};
static std::atomic<bool> s_softoff_nv_armed{false};

static void run(void (*hook)()) { if (hook) hook(); }

static void hold_progress(float fraction)
{
    if (s_hooks->holdProgress) s_hooks->holdProgress(fraction);
}

void power_gate_init(const PowerGateHooks &hooks) { s_hooks = &hooks; }

bool power_gate_hold_qualified() { return s_wake_hold_qualified; }

void power_gate_stop_ulp()
{
    ulp_riscv_timer_stop();
    ulp_riscv_halt();
}

/* Out of line: two callers below, one of them a task of its own. */
static void __attribute__((noinline)) softoff_gate_write()
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(SOFTOFF_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) err = nvs_set_u8(handle, SOFTOFF_NVS_KEY, 1);
    if (err == ESP_OK) err = nvs_commit(handle);
    if (handle) nvs_close(handle);
    if (err != ESP_OK) {
        s_softoff_nv_armed.store(false);
        ESP_LOGE(TAG, "Failed to persist soft-off gate: %s", esp_err_to_name(err));
    }
    run(s_hooks->afterMarker);
}

/* NVS writes flash, and a flash operation on a task whose stack is in PSRAM
 * asserts (spi_flash: esp_task_stack_is_sane_cache_disabled) -- abort(), a
 * PANIC and a core dump instead of the soft-off. The worker's stack is in
 * PSRAM, and its soft-off job is where SLEEP_PENDING is usually seen first. From
 * such a task the write runs on a short-lived one with an internal stack, and
 * is waited for (bounded: the STM cuts the rail ~500 ms after it asked). */
void power_gate_arm()
{
    if (s_softoff_nv_armed.exchange(true)) return;
    /* A power-off is where the settings write queue has to have finished: a
     * slider moved a second ago lives in RAM until its cooldown comes round.
     * Ask for it here, before the gate, on the queue's own internal-stack task
     * -- the STM cuts the rail a few hundred ms after it asks, and the gate
     * write below is the one that must not be cut short. */
    run(s_hooks->flushSettings);
    if (esp_ptr_internal(pxTaskGetStackStart(nullptr))) {
        softoff_gate_write();
        return;
    }
    static std::atomic<bool> s_written{false};
    if (xTaskCreatePinnedToCore([](void*) {
            softoff_gate_write();
            s_written.store(true);
            vTaskDelete(nullptr);
        }, "softoff_nv", 4096, nullptr, 5, nullptr, tskNO_AFFINITY) != pdPASS) {
        s_softoff_nv_armed.store(false);
        ESP_LOGE(TAG, "Failed to persist soft-off gate: %s", "no task");
        return;
    }
    /* afterMarker erases flash sectors: a restart must not come in between. */
    const int polls = s_hooks->afterMarker ? 120 : 40;
    for (int i = 0; i < polls && !s_written.load(); ++i) vTaskDelay(pdMS_TO_TICKS(10));
}

bool power_gate_is_armed()
{
    nvs_handle_t handle = 0;
    uint8_t value = 0;
    esp_err_t err = nvs_open(SOFTOFF_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) err = nvs_get_u8(handle, SOFTOFF_NVS_KEY, &value);
    if (handle) nvs_close(handle);
    const bool armed = err == ESP_OK && value == 1;
    s_softoff_nv_armed.store(armed);
    return armed;
}

static void clear_softoff_gate()
{
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(SOFTOFF_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) err = nvs_erase_key(handle, SOFTOFF_NVS_KEY);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(handle);
    if (handle) nvs_close(handle);
    if (err == ESP_OK) {
        s_softoff_nv_armed.store(false);
    } else {
        ESP_LOGE(TAG, "Failed to clear soft-off gate: %s", esp_err_to_name(err));
    }
}

/* Armed soft-off gate: how often the dark ESP re-checks the STM, and after
 * how many checks in a row with the STM unreadable it gives up and boots
 * (it then shows its own UI, e.g. the STM-in-DFU screen). Survives deep
 * sleep in RTC memory. */
#define STM_GATE_RECHECK_US        (60LL * 1000 * 1000)
#define STM_GATE_MAX_UNREADABLE    3
RTC_DATA_ATTR static uint8_t s_gate_unreadable_checks;

[[noreturn]] static void deep_sleep_until_stm_wake()
{
    const gpio_num_t wakePin = (gpio_num_t)BSP_UART_RX;
    esp_err_t err = ESP_ERR_INVALID_ARG;

    run(s_hooks->beforeSleep);

    if (rtc_gpio_is_valid_gpio(wakePin)) {
        err = rtc_gpio_init(wakePin);
        if (err == ESP_OK) err = rtc_gpio_set_direction(wakePin, RTC_GPIO_MODE_INPUT_ONLY);
        if (err == ESP_OK) err = rtc_gpio_pullup_en(wakePin);
        if (err == ESP_OK) err = rtc_gpio_pulldown_dis(wakePin);
        if (err == ESP_OK) {
            err = esp_sleep_enable_ext1_wakeup_io(1ULL << (uint32_t)wakePin,
                                                  ESP_EXT1_WAKEUP_ANY_LOW);
        }
    }

    if (err == ESP_OK) {
        /* Also wake on a timer and look again: an STM that never sends UART
         * traffic again (ROM DFU, wedged) left this sleep with no way out —
         * a dark unit with no UI. wait_for_stm_power_state() decides. */
        esp_sleep_enable_timer_wakeup(STM_GATE_RECHECK_US);
        ESP_LOGI(TAG, "Entering ESP deep sleep; STM UART RX GPIO%d (or %d s timer) is wake source",
                 (int)wakePin, (int)(STM_GATE_RECHECK_US / 1000000));
        esp_deep_sleep_start();
    }

    /* Unreachable in practice (GPIO9 is an RTC IO); stay dark rather than
     * continue the application. */
    ESP_LOGE(TAG, "Cannot arm STM wake for ESP deep sleep: %s",
             esp_err_to_name(err));
    while (true) vTaskDelay(portMAX_DELAY);
}

static uint8_t wait_for_stm_power_state()
{
    uint8_t state = PWR_STATE_AWAKE;
    bool waitingLogged = false;

    /* On USB, the STM's EN pull is a reset, not a power loss — hence the NVS
     * marker. Only SLEEP/SHIP_PENDING means a soft-off is really in progress;
     * any other readable state means the marker is stale and booting is safe.
     * Staying dark on a stale marker livelocks against the STM watchdog. */
    if (power_gate_is_armed()) {
        ESP_LOGI(TAG, "Persistent soft-off marker present; waiting for explicit STM wake");
        const bool readable = stm32_i2c_read_u8(REG_IN_PWR_STATE, &state) == ESP_OK;
        if (readable && state != PWR_STATE_SLEEP_PENDING && state != PWR_STATE_SHIP_PENDING) {
            clear_softoff_gate();
            s_gate_unreadable_checks = 0;
            ESP_LOGI(TAG, "Soft-off gate released by STM state 0x%02X", state);
            return state;
        }
        if (readable) {
            s_gate_unreadable_checks = 0;          // a soft-off STM answers: stay dark
        } else if (++s_gate_unreadable_checks >= STM_GATE_MAX_UNREADABLE) {
            s_gate_unreadable_checks = 0;
            clear_softoff_gate();
            ESP_LOGE(TAG, "STM unreadable for %d gate checks; leaving the soft-off gate",
                     STM_GATE_MAX_UNREADABLE);
            return PWR_STATE_AWAKE;
        }
        deep_sleep_until_stm_wake();
    }

    /* The ESP's own VBUS can power it while the STM stays in soft-off, so an
     * unavailable STM is never permission to boot. Wait for a published state —
     * but not forever: a dead I2C link (wedged bus, STM mid-reflash) once held
     * this loop for good, and a device that can never leave a dark gate is a
     * brick with a charged battery. After the deadline we boot anyway, loudly;
     * every later sync still goes through the normal handlers. */
    const int64_t gateDeadlineUs = esp_timer_get_time() + 10 * 1000 * 1000;
    while (stm32_i2c_read_u8(REG_IN_PWR_STATE, &state) != ESP_OK) {
        if (!waitingLogged) {
            ESP_LOGI(TAG, "STM unavailable; holding ESP in dark soft-off gate");
            waitingLogged = true;
        }
        if (esp_timer_get_time() > gateDeadlineUs) {
            ESP_LOGE(TAG, "STM state unreadable for 10 s; leaving the gate and booting");
            return PWR_STATE_AWAKE;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (waitingLogged) {
        ESP_LOGI(TAG, "STM link restored with power state 0x%02X", state);
    }
    return state;
}

[[noreturn]] void power_gate_soft_off()
{
    if (!s_esp_softoff_started.exchange(true)) {
        power_gate_arm();
        run(s_hooks->padsDark);
        stm32_pwr_sync_ack();
        /* Let the WS2812 clear frame and the ACK leave the peripherals before
         * resetting — on USB power the reset is the only power boundary. */
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_restart();
    }
    while (true) vTaskDelay(portMAX_DELAY);
}

static void wait_for_stm_cancelled_wake()
{
    ESP_LOGI(TAG, "STM cancelled wake hold; waiting for soft-off");
    power_gate_arm();
    run(s_hooks->padsDim);

    /* STM owns this transition. Do not send a second POWEROFF command: it can
     * become a deferred request and put the next successful wake back to sleep.
     * ACK SLEEP_PENDING directly once it appears, then wait for the rail cut. */
    while (true) {
        uint8_t state = PWR_STATE_AWAKE;
        if (stm32_i2c_read_u8(REG_IN_PWR_STATE, &state) == ESP_OK &&
            state == PWR_STATE_SLEEP_PENDING) {
            power_gate_soft_off();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void return_to_soft_off_after_cancelled_wake()
{
    ESP_LOGI(TAG, "Wake hold cancelled; returning to soft-off");
    power_gate_arm();
    run(s_hooks->padsDim);

    /* Retry: a transient I2C/UART failure must never turn a short accidental
     * press into a full boot. The rail normally goes after the first command. */
    while (true) {
        if (!s_hooks->sendPowerOff()) {
            ESP_LOGW(TAG, "Failed to request soft-off after cancelled wake; retrying");
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

static void qualify_power_button_wake(uint8_t pwrState)
{
    if (pwrState == PWR_STATE_SLEEP_PENDING) wait_for_stm_cancelled_wake();
    if (pwrState != PWR_STATE_WOKE) return;

    uint16_t proto = 0;
    esp_err_t identErr =
        stm32_i2c_get_cached_ident(&proto, nullptr, nullptr, nullptr);
    if (identErr != ESP_OK) {
        /* bsp_stm32_init() may have probed while the STM was still asleep. */
        identErr = stm32_i2c_probe(&proto, nullptr, nullptr, nullptr);
    }
    const bool stmWakeTelemetry = identErr == ESP_OK && proto >= 0x000B;

    /* Proto 0x000B tells whether BTN1 caused the wake; encoder/IMU/USB wakes
     * bypass this gate and stay immediate. */
    uint8_t wake[3] = {};
    if (stmWakeTelemetry) {
        if (stm32_i2c_read(REG_IN_PWR_HOLD_HI, wake, sizeof(wake)) != ESP_OK) return;
        const bool active = (wake[2] & PWR_WAKE_FLAG_ACTIVE) != 0;
        const bool qualified = (wake[2] & PWR_WAKE_FLAG_QUALIFIED) != 0;
        if (qualified) {
            s_wake_hold_qualified = true;
            return;
        }
        if (!active) return;
    }

    const uint32_t fallbackStartMs = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t initialHeldMs = stmWakeTelemetry
        ? (uint32_t)(((uint16_t)wake[0] << 8) | wake[1])
        : 0;
    ESP_LOGI(TAG, "Power-button wake: %u/%u ms elapsed at qualification start%s",
             (unsigned)initialHeldMs, (unsigned)WAKE_HOLD_MS,
             stmWakeTelemetry ? " (STM clock)" : " (ESP fallback)");

    run(s_hooks->holdBegin);

    int64_t releasedSinceUs = 0;
    while (true) {
        const int64_t nowUs = esp_timer_get_time();
        uint32_t heldMs = (uint32_t)(nowUs / 1000) - fallbackStartMs;

        uint8_t buttons = 0;
        bool readOk = false;
        bool pressed = false;
        bool stmQualified = false;
        if (stmWakeTelemetry) {
            readOk = stm32_i2c_read(REG_IN_PWR_HOLD_HI, wake, sizeof(wake)) == ESP_OK;
            if (readOk) {
                heldMs = (uint32_t)(((uint16_t)wake[0] << 8) | wake[1]);
                pressed = (wake[2] & PWR_WAKE_FLAG_ACTIVE) != 0;
                stmQualified = (wake[2] & PWR_WAKE_FLAG_QUALIFIED) != 0;
                if (!pressed && !stmQualified) wait_for_stm_cancelled_wake();
            }
        } else {
            readOk = stm32_i2c_read_u8(REG_IN_BUTTONS, &buttons) == ESP_OK;
            pressed = readOk && ((buttons & 0x01u) != 0);
        }

        if (pressed) {
            releasedSinceUs = 0;
        } else if (releasedSinceUs == 0) {
            releasedSinceUs = nowUs;
        } else if ((nowUs - releasedSinceUs) >=
                   (int64_t)WAKE_RELEASE_DEBOUNCE_MS * 1000) {
            return_to_soft_off_after_cancelled_wake();
        }

        hold_progress((float)heldMs / (float)WAKE_HOLD_MS);

        // Require a live pressed sample at the finish line too — an I2C
        // dropout or a release just before 1.5 s must not qualify.
        if (stmQualified || (heldMs >= WAKE_HOLD_MS && pressed)) {
            hold_progress(1.0f);
            s_wake_hold_qualified = true;
            ESP_LOGI(TAG, "Power-button wake accepted");
            return;
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

PowerGateWake power_gate_wait_for_wake()
{
    const uint8_t pwrState = wait_for_stm_power_state();
    qualify_power_button_wake(pwrState);
    return pwrState == PWR_STATE_CHARGE ? PowerGateWake::Charge : PowerGateWake::Normal;
}
