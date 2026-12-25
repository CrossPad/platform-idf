// A firmware for a slot with nothing in it but the slot rule and the slot
// registry (main/fw_slots.cpp keeps the real one). Type `help`.

#include <stdio.h>
#include <string.h>

#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "boot_handover.h"
#include "stm32_hal_init.h"
#include "stub.h"

using namespace boot_handover;

static constexpr uint32_t kConfirmMs = 10000;   // as main.cpp

static const PowerGateHooks kHooks = {
    .flushSettings = nullptr,
    .afterMarker = boot_handover_slot_power_off,
    .beforeSleep = nullptr,
    .padsDark = nullptr,
    .padsDim = nullptr,
    .holdBegin = nullptr,
    .holdProgress = nullptr,
    .sendPowerOff = stub_send_power_off,
};

static void registry_write(uint8_t slot, uint8_t state)
{
    uint8_t sha[32];
    nvs_handle_t h;
    if (esp_partition_get_sha256(esp_ota_get_running_partition(), sha) != ESP_OK ||
        nvs_open("fw_slots", NVS_READWRITE, &h) != ESP_OK)
        return;
    nvs_set_blob(h, slot ? "b_sha" : "a_sha", sha, sizeof(sha));
    nvs_set_u8(h, slot ? "b_state" : "a_state", state);
    nvs_commit(h);
    nvs_close(h);
}

extern "C" void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    const uint8_t self = boot_handover_self();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(esp_ota_get_running_partition(), &st);
    const bool trial = st == ESP_OTA_IMG_PENDING_VERIFY;
    stub_boot_marker("SLOT");
    registry_write(self, trial ? 2 : 3);   // crosspad::FwSlotState: Trial, Confirmed
    boot_handover_slot_start(power_gate_is_armed(), kNoSlot);
    printf("SLOT: %c runs, %s\n", 'A' + self, trial ? "on trial" : "confirmed");

    const Fail fail = stub_fail_take(kFailSlot);
    stub_fail_at(fail, Fail::Crash);
    stub_fail_at(fail, Fail::Hang);
    const bool charge = stub_hardware(kHooks) == PowerGateWake::Charge;
    printf("SLOT: past the wake gate%s\n", charge ? ", charge screen" : "");
    if (fail == Fail::HangLate) stm32_hal_heartbeat_suspend(true);   // silent, as a firmware that hangs whole
    stub_fail_at(fail, Fail::HangLate);
    boot_handover_slot_running();

    bool confirmed = !trial;
    while (true) {
        if (!confirmed && esp_timer_get_time() / 1000 > kConfirmMs) {
            confirmed = true;
            esp_ota_mark_app_valid_cancel_rollback();
            registry_write(self, 3);
            printf("SLOT: confirmed\n");
        }
        if (stub_power_off_pending()) {
            printf("SLOT: switched off\n");
            power_gate_soft_off();
        }
        if (const char *line = stub_console_line()) {
            if (!strcmp(line, "launcher")) {
                boot_handover_to_launcher(Cause::User, 0);
                printf("SLOT: no launcher\n");
            } else if (!strcmp(line, "restart")) {
                esp_restart();
            } else if (!strcmp(line, "crash")) {
                stub_fail_at(Fail::Crash, Fail::Crash);
            } else if (!strcmp(line, "hang")) {
                stm32_hal_heartbeat_suspend(true);
                stub_fail_at(Fail::Hang, Fail::Hang);
            } else if (!strcmp(line, "off")) {
                printf("SLOT: power off: %s\n", stub_send_power_off() ? "asked" : "the STM does not answer");
            } else {
                printf("SLOT: launcher | restart | crash | hang | off\n");
            }
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}
