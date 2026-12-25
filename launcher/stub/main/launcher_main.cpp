// A launcher whose screen is the console: starts, counts down, starts slots and
// updates itself through one. Type `help`.

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "boot_handover.h"
#include "stm32_i2c.h"
#include "stm32_reg_map.h"
#include "stub.h"

using namespace boot_handover;

static uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

static char slot_letter(uint8_t slot) { return slot < 2 ? (char)('A' + slot) : '-'; }

static const PowerGateHooks kHooks = {
    .flushSettings = nullptr,
    .afterMarker = boot_handover_launcher_off,
    .beforeSleep = boot_handover_launcher_off,
    .padsDark = nullptr,
    .padsDim = nullptr,
    .holdBegin = nullptr,
    .holdProgress = nullptr,
    .sendPowerOff = stub_send_power_off,
};

static void print_record()
{
    nvs_handle_t h;
    printf("LAUNCHER: record");
    if (nvs_open("launcher", NVS_READONLY, &h) == ESP_OK) {
        for (uint8_t i = 0; i < (uint8_t)Key::Count; ++i) {
            uint16_t v;
            if (nvs_get_u16(h, keyName((Key)i), &v) == ESP_OK) printf(" %s=%u", keyName((Key)i), v);
        }
        nvs_close(h);
    }
    printf("\n");
}

static void print_slots()
{
    for (uint8_t s = 0; s < 2; ++s) {
        const esp_partition_t *p = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, s ? ESP_PARTITION_SUBTYPE_APP_OTA_1 : ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
        esp_app_desc_t d;
        if (p && esp_ota_get_partition_description(p, &d) == ESP_OK)
            printf("LAUNCHER: slot %c %s %s\n", slot_letter(s), d.project_name, d.version);
        else
            printf("LAUNCHER: slot %c empty\n", slot_letter(s));
    }
}

/* What an update does with a downloaded image: into the slot that did not run
 * last, then a start on trial. Here the image is this one. */
static bool copy_self_to(uint8_t slot)
{
    const esp_partition_t *from = esp_ota_get_running_partition();
    const esp_partition_t *to = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, slot ? ESP_PARTITION_SUBTYPE_APP_OTA_1 : ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    static uint8_t buf[4096];
    if (!to || esp_partition_erase_range(to, 0, from->size) != ESP_OK) return false;
    for (size_t at = 0; at < from->size; at += sizeof(buf)) {
        if (esp_partition_read(from, at, buf, sizeof(buf)) != ESP_OK ||
            esp_partition_write(to, at, buf, sizeof(buf)) != ESP_OK)
            return false;
    }
    return true;
}

static void start(uint8_t slot, StartBy by)
{
    printf("LAUNCHER: starting slot %c (%s)\n", slot_letter(slot), by == StartBy::Countdown ? "countdown" : "asked");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!boot_handover_start_slot(slot, by)) printf("LAUNCHER: slot %c not started\n", slot_letter(slot));
}

static void command(const char *line)
{
    char a[12] = "", b[12] = "";
    unsigned n = 1;
    if (sscanf(line, "start %1[ABab]", a) == 1) {
        start((a[0] | 0x20) - 'a', StartBy::Person);
    } else if (sscanf(line, "update %1[ABab]", a) == 1) {
        const uint8_t slot = (a[0] | 0x20) - 'a';
        printf("LAUNCHER: copying itself to slot %c\n", slot_letter(slot));
        if (copy_self_to(slot)) start(slot, StartBy::Person);
        else                    printf("LAUNCHER: copy failed\n");
    } else if (sscanf(line, "fail %11s %11s %u", a, b, &n) >= 2) {
        const Fail how = !strcmp(b, "crash") ? Fail::Crash : !strcmp(b, "hang") ? Fail::Hang
                         : !strcmp(b, "hanglate") ? Fail::HangLate : Fail::None;
        const bool ok = stub_fail_set(a, how, how == Fail::None ? 0 : (uint8_t)n);
        printf("LAUNCHER: next %u start(s) of %s: %s%s\n", n, a, b, ok ? "" : " (not saved)");
    } else if (!strcmp(line, "off")) {
        printf("LAUNCHER: power off: %s\n", stub_send_power_off() ? "asked" : "the STM does not answer");
    } else if (!strcmp(line, "restart")) {
        esp_restart();
    } else if (!strcmp(line, "status")) {
        print_record();
        print_slots();
    } else if (!strcmp(line, "stay")) {
        printf("LAUNCHER: staying\n");
    } else {
        printf("LAUNCHER: stay | start A|B | update A|B | status | off | restart |\n"
               "          fail launcher|trial|slot crash|hang|hanglate|none [times]\n");
    }
}

/* Pads, the encoder's button and its turns, as the countdown wants them. */
struct Inputs {
    uint32_t held = 0;
    uint8_t  detent = 0;
    void read()
    {
        uint8_t r[3];
        if (stm32_i2c_read(REG_IN_ENCODER, r, sizeof(r)) != ESP_OK) return;
        held = (uint32_t)r[1] << 8 | r[2] | (r[0] & 0x80 ? 1u << 16 : 0);
        detent = r[0] & 0x0F;
    }
};

[[noreturn]] static void menu(const LauncherDecision &d)
{
    static const char *const kCause[] = {"none", "user", "crash", "watchdog", "launcher_failed", "trial_failed",
                                         "launcher_updated"};
    const char *cause = (uint8_t)d.cause < 7 ? kCause[(uint8_t)d.cause] : "?";
    bool counting = d.outcome == Outcome::MenuCountdown;
    printf("LAUNCHER: menu %s slot=%c cause=%s at=%lu ms\n",
           counting ? "countdown" : d.outcome == Outcome::DidNotStart ? "did_not_start" : "waiting",
           slot_letter(d.slot), cause, (unsigned long)now_ms());

    Inputs in;
    in.read();
    uint32_t before = in.held;
    Countdown countdown(now_ms());
    countdown.update(now_ms(), in.held, in.detent);   // what is down now does not count
    uint32_t said = kCountdownMs / 1000 + 1;
    uint32_t typed = 0;
    while (true) {
        if (stub_power_off_pending()) {
            printf("LAUNCHER: switched off\n");
            power_gate_soft_off();
        }
        in.read();
        const char *line = stub_console_line();
        if (line) typed += 16;   // any change counts, see Countdown::update()
        const uint32_t hit = in.held & ~before;
        before = in.held;
        if (counting) {
            const uint32_t left = (countdown.leftMs(now_ms()) + 999) / 1000;
            switch (countdown.update(now_ms(), in.held, in.detent + typed)) {
                case Countdown::State::Running:
                    if (left < said) printf("LAUNCHER: countdown %lu\n", (unsigned long)(said = left));
                    break;
                case Countdown::State::Stopped:
                    counting = false;
                    printf("LAUNCHER: countdown stopped\n");
                    break;
                case Countdown::State::Expired:
                    counting = false;
                    start(d.slot, StartBy::Countdown);
                    break;
            }
        }
        if (hit & 3) start(hit & 1 ? 0 : 1, StartBy::Person);   // pads 1 and 2
        if (line) command(line);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

extern "C" void app_main(void)
{
    boot_handover_launcher_begin();
    stub_boot_marker("LAUNCHER");
    const uint8_t self = boot_handover_self();
    const Fail fail = stub_fail_take(self == kNoSlot ? kFailInstalled : kFailTrial);
    stub_fail_at(fail, Fail::Crash);
    stub_fail_at(fail, Fail::Hang);
    power_gate_stop_ulp();

    const bool charge = stub_hardware(kHooks) == PowerGateWake::Charge;
    stub_fail_at(fail, Fail::HangLate);

    uint8_t wd[2];
    const bool wdKnown = stm32_i2c_read(REG_ESP_RST_WD_TOTAL_HI, wd, sizeof(wd)) == ESP_OK;
    LauncherDecision d =
        boot_handover_launcher_decide(charge, wdKnown, wdKnown ? (uint16_t)(wd[0] << 8 | wd[1]) : 0);

    if (d.outcome == Outcome::PassCharge) {
        printf("LAUNCHER: charge screen, passed on\n");
        start(d.slot, StartBy::Charge);
    } else if (d.outcome == Outcome::InstallSelf) {
        printf("LAUNCHER: on trial in slot %c, installing itself\n", slot_letter(self));
        const Install r = boot_handover_install_self();
        printf("LAUNCHER: not installed: %d\n", (int)r);
    }
    boot_handover_launcher_menu_up();
    menu(d);
}
