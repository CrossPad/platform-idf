// The launcher: gets the board at power-up, looks for updates and starts the
// firmware that ran last, or the one it is told to. Its screen is home.cpp;
// the console shows its state and takes orders too (type `help`), and is all
// there is on a board whose panel does not come up.
//
// The "LAUNCHER: ..." lines are printf, whatever the log level is: crosspad-hil
// tells a launcher's restarts from a crash loop by them.

#include <stdio.h>
#include <string.h>

#include "hal/usb_serial_jtag_ll.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "NvsSettingsStore.hpp"
#include "board.h"
#include "boot_handover.h"
#include "crosspad_seal.h"
#include "bsp/esp-bsp.h"
#include "fw_slots.h"
#include "fw_updater.h"
#include "home.h"
#include "home_model.hpp"
#include "power_gate.h"
#include "screen.h"
#include "services.h"
#include "stm32_i2c.h"
#include "stm32_reg_map.h"
#include "wifi_creds.h"
#include "wifi_link.h"

using namespace boot_handover;

static uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }
static char slot_letter(uint8_t slot) { return slot < 2 ? (char)('A' + slot) : '-'; }

static const PowerGateHooks kHooks = {
    .flushSettings = [] { NvsSettingsStore::queueFlushWait("soft-off", 400); },
    .afterMarker = boot_handover_launcher_off,
    .beforeSleep = boot_handover_launcher_off,
    .padsDark = screen_pads_dark,
    .padsDim = screen_pads_dark,
    .holdBegin = nullptr,
    .holdProgress = nullptr,
    .sendPowerOff = board_send_power_off,
};

static void boot_line()
{
    static const char *const kReason[] = {"UNKNOWN", "POWERON", "EXT", "SW", "PANIC", "INT_WDT", "TASK_WDT", "WDT",
                                          "DEEPSLEEP", "BROWNOUT"};
    const unsigned r = esp_reset_reason();
    printf("\nLAUNCHER: boot version=%s from=%s reset=%s at=%lu ms\n", esp_app_get_description()->version,
           esp_ota_get_running_partition()->label, r < sizeof(kReason) / sizeof(kReason[0]) ? kReason[r] : "OTHER",
           (unsigned long)now_ms());
}

/* The slot whose settings are in NVS: the one that ran last, and that is the
 * failed one while a failure is on record. */
static uint8_t s_settingsOf = kNoSlot;
/* Never written to: what a bad update falls back to. */
static uint8_t s_lastGood = kNoSlot;
/* The home is on the panel; without it the console is all there is. */
static bool s_screen;

/* Off the USB bus, as a pulled cable: the chip's serial port hangs on the same
 * two pins as the firmware's own USB. A computer that misses the change from
 * one to the other keeps the old device and never sees the new one. */
static void usb_detach(bool detach)
{
    constexpr usb_serial_jtag_pull_override_vals_t kNone{};
    if (detach) usb_serial_jtag_ll_phy_enable_pull_override(&kNone);
    else usb_serial_jtag_ll_phy_disable_pull_override();
}

/* Returns only when it did not start: why, null for a charge start. */
static const char *start(uint8_t slot, StartBy by)
{
    const char *why = nullptr;
    /* A charge start changes nothing the user has, and has no card to save to. */
    if (by != StartBy::Charge) {
        /* Everything that can refuse comes before the first write. A download
         * runs its install itself: a restart would leave a slot half written. */
        if (slot == boot_handover_self()) why = "that slot holds the launcher";
        else if (services_downloading()) why = "an update is being downloaded or installed";
        if (why) {
            printf("LAUNCHER: slot %c refused: %s\n", slot_letter(slot), why);
            return why;
        }
        if (!fw_slot_hands_over(slot_letter(slot)))
            printf("LAUNCHER: slot %c does not hand over: it starts at every power-up from now on\n", slot_letter(slot));
        NvsSettingsStore::queueFlushWait("start", 400);   // before the settings are read for the package
        if (!fw_switch_prepare(s_settingsOf < 2 ? slot_letter(s_settingsOf) : 0, slot_letter(slot),
                               by == StartBy::Person, &why)) {
            printf("LAUNCHER: slot %c refused: %s\n", slot_letter(slot), why);
            return why;
        }
        services_stop();
    }
    printf("LAUNCHER: starting slot %c (%s)\n", slot_letter(slot), by == StartBy::Countdown ? "countdown" : "asked");
    fflush(stdout);
    if (s_screen) screen_light(false);
    usb_detach(true);
    vTaskDelay(pdMS_TO_TICKS(100));
    if (boot_handover_start_slot(slot, by)) return nullptr;
    usb_detach(false);
    printf("LAUNCHER: slot %c not started\n", slot_letter(slot));
    if (s_screen) screen_light(true);
    if (by == StartBy::Charge) return nullptr;
    services_menu_up();   // the menu goes on, and with it the update checks
    return "nothing there that can start";
}

static void obey(const Order &o)
{
    const char *why = nullptr;
    switch (o.kind) {
        case Order::Kind::Start:
            home_start_failed(start((uint8_t)(o.slot - 'A'), o.byItself ? StartBy::Countdown : StartBy::Person));
            break;
        case Order::Kind::Install: {
            const bool ok = o.slot != slot_letter(s_lastGood) && fw_install_start(o.text, o.slot, false, &why);
            printf("LAUNCHER: installing %s into slot %c%s%s\n", o.text, o.slot, ok ? "" : " refused: ",
                   ok ? "" : why ? why : "it is the one to fall back to");
            home_install_answer(ok, why);
            break;
        }
        case Order::Kind::Forget: wifi_creds_forget(o.text); break;
        case Order::Kind::Save: home_save(); break;
        case Order::Kind::PowerOff: board_send_power_off(); break;
    }
}

static void print_status()
{
    static const char *const kState[] = {"empty", "installed", "trial", "confirmed", "rolledback"};
    /* What esp_get_free_internal_heap_size() counts: without the RTC RAM, which no buffer of a driver can be in. */
    static constexpr uint32_t kRam = MALLOC_CAP_8BIT | MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    FwSlotInfo slots[2];
    fw_slots_get(slots);
    for (const FwSlotInfo &s : slots)
        printf("LAUNCHER: slot %c kit=%s version=%s state=%s package=%s\n", s.label, s.kit[0] ? s.kit : "-",
               s.version[0] ? s.version : "-", (unsigned)s.state < 5 ? kState[(unsigned)s.state] : "?",
               s.package[0] ? s.package : "-");
    char latest[FWU_VERSION_LEN], err[FWU_ERROR_LEN];
    fw_updater_latest(latest, sizeof(latest));
    fw_updater_error(err, sizeof(err));
    printf("LAUNCHER: updates state=%s progress=%u kit=%s running=%s latest=%s err=%s\n",
           fw_updater_state_name(fw_updater_state()), fw_updater_progress(), services_kit(), services_version(),
           latest[0] ? latest : "-", err[0] ? err : "-");
    printf("LAUNCHER: wifi state=%u internal_free=%lu internal_low=%lu screen_stack_free=%lu main_stack_free=%lu\n",
           wifi_link_state(),
           (unsigned long)heap_caps_get_free_size(kRam), (unsigned long)heap_caps_get_minimum_free_size(kRam),
           s_screen ? (unsigned long)screen_stack_free() : 0ul, (unsigned long)uxTaskGetStackHighWaterMark(nullptr));
}

static void print_catalog()
{
    size_t n = 0;
    fw_updater_catalog_each([](const FwCatalogEntry *e, void *ctx) {
        ++*static_cast<size_t *>(ctx);
        printf("LAUNCHER: catalog %s %s%s%s%s\n", e->kit, e->version, e->beta ? " beta" : "",
               e->community ? " community" : "", e->onCard ? " on_card" : "");
        return true;
    }, &n);
    printf("LAUNCHER: catalog end count=%u\n", (unsigned)n);
}

static void command(const char *line)
{
    char kit[FWU_KIT_LEN], version[FWU_VERSION_LEN], slot[2], refusal[FWU_ERROR_LEN] = "";
    if (sscanf(line, "start %1[AB]", slot) == 1) {
        if (s_screen) home_starting();
        const char *why = start((uint8_t)(slot[0] - 'A'), StartBy::Person);
        if (s_screen) home_start_failed(why);
    } else if (sscanf(line, "install %15s %23s %1[AB]", kit, version, slot) == 3) {
        FwSlotInfo slots[2];
        fw_slots_get(slots);
        char pkg[FWU_KIT_LEN + FWU_VERSION_LEN + 2];
        snprintf(pkg, sizeof(pkg), "%s-%s", kit, version[0] == 'v' ? version + 1 : version);
        const bool comesBack = s_lastGood < 2 && fw_library_hands_over(pkg) && fw_slot_hands_over(slot_letter(s_lastGood));
        if (slot[0] == slot_letter(s_lastGood))
            printf("LAUNCHER: install refused: slot %c is the one to fall back to\n", slot[0]);
        else if (!launcher::mayInstall(slots, s_lastGood, kit, slot[0], comesBack))
            printf("LAUNCHER: install refused: slot %c has the only main firmware\n", slot[0]);
        else if (fw_updater_download_start(kit, version, true, slot[0], refusal, sizeof(refusal)))
            printf("LAUNCHER: installing %s %s into slot %c\n", kit, version, slot[0]);
        else
            printf("LAUNCHER: install refused: %s\n", refusal);
    } else if (sscanf(line, "press %15s", kit) == 1) {
        printf("LAUNCHER: press %s: %s\n", kit, s_screen && home_press(kit) ? "ok" : "no such row");
    } else if (!strcmp(line, "check")) {
        const bool ok = fw_updater_check_start(refusal, sizeof(refusal));
        printf("LAUNCHER: check %s\n", ok ? "started" : refusal);
    } else if (!strcmp(line, "catalog")) {
        print_catalog();
    } else if (!strcmp(line, "status")) {
        print_status();
    } else if (!strcmp(line, "stay")) {
        printf("LAUNCHER: staying\n");
    } else if (!strcmp(line, "off")) {
        printf("LAUNCHER: power off: %s\n", board_send_power_off() ? "asked" : "the STM does not answer");
    } else if (!strcmp(line, "restart")) {
        services_stop();
        esp_restart();
    } else {
        printf("LAUNCHER: stay | start A|B | press <kit> | check | catalog | install <kit> <version> A|B | status | off | restart\n");
    }
}

/* Tells what the updater does, once per state: a check ends in a line. */
static void watch_updater()
{
    static fwu_state_t said = FWU_IDLE;
    const fwu_state_t state = fw_updater_state();
    if (state == said) return;
    said = state;
    print_status();
}

/* The STM counts idle time by its own inputs and would switch the board off
 * under a long download. */
static void keep_awake()
{
    static uint32_t told = 0;
    if (!services_downloading() || now_ms() - told < 30000) return;
    told = now_ms();
    stm32_i2c_write_u8(REG_CMD_USER_ACTIVITY, 1);
}

[[noreturn]] static void menu(const LauncherDecision &d)
{
    static const char *const kCause[] = {"none", "user", "crash", "watchdog", "launcher_failed", "trial_failed",
                                         "launcher_updated"};
    bool counting = d.outcome == Outcome::MenuCountdown;
    printf("LAUNCHER: menu %s slot=%c cause=%s at=%lu ms\n",
           counting ? "countdown" : d.outcome == Outcome::DidNotStart ? "did_not_start" : "waiting",
           slot_letter(d.slot), (uint8_t)d.cause < 7 ? kCause[(uint8_t)d.cause] : "?", (unsigned long)now_ms());

    /* The home counts down by itself, and its inputs are LVGL's. */
    while (s_screen) {
        if (board_power_off_pending()) {
            printf("LAUNCHER: switched off\n");
            power_gate_soft_off();
        }
        if (const char *line = board_console_line()) {
            home_touched();
            command(line);
        }
        watch_updater();
        keep_awake();
        Order o;
        if (home_order(o, 20)) obey(o);
    }

    Inputs in;
    in.read();
    Countdown countdown(now_ms());
    countdown.update(now_ms(), in.held, in.detent);   // what is down now does not count
    uint32_t said = kCountdownMs / 1000 + 1;
    uint32_t typed = 0;
    while (true) {
        if (board_power_off_pending()) {
            printf("LAUNCHER: switched off\n");
            power_gate_soft_off();
        }
        in.read();
        const char *line = board_console_line();
        if (line) typed += 16;   // any change counts, see Countdown::update()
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
        if (line) command(line);
        watch_updater();
        keep_awake();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

extern "C" void app_main(void)
{
    seal_init();   // before anything may restart: it clears the key the bootloader left
    boot_handover_launcher_begin();
    boot_line();
    const uint8_t self = boot_handover_self();
    power_gate_stop_ulp();
    const bool charge = board_start(kHooks) == PowerGateWake::Charge;

    uint8_t wd[2];
    const bool wdKnown = stm32_i2c_read(REG_ESP_RST_WD_TOTAL_HI, wd, sizeof(wd)) == ESP_OK;
    LauncherDecision d =
        boot_handover_launcher_decide(charge, wdKnown, wdKnown ? (uint16_t)(wd[0] << 8 | wd[1]) : 0);
    s_lastGood = d.rec.lastGood;
    s_settingsOf = d.rec.failed != kNoSlot ? d.rec.failed : d.rec.lastGood;

    if (d.outcome == Outcome::PassCharge) {
        printf("LAUNCHER: charge screen, passed on\n");
        start(d.slot, StartBy::Charge);
    }

    bsp_display_reset_early();   // the panel settles while the services start
    services_start(d.slot < 2 ? d.slot : d.rec.lastGood);
    /* It would have the board for good from then on: a person's decision. */
    if (d.outcome == Outcome::MenuCountdown && !fw_slot_hands_over(slot_letter(d.slot))) d.outcome = Outcome::MenuWaiting;
    if (screen_start()) {
        home_open(d);
        screen_light(true);
        s_screen = true;
    }
    if (d.outcome == Outcome::InstallSelf) {
        /* Only now, with the home drawn: a launcher that cannot bring up what it
         * needs must not take the place of one that can. */
        printf("LAUNCHER: on trial in slot %c, installing itself\n", slot_letter(self));
        if (s_screen) printf("LAUNCHER: not installed: %d\n", (int)boot_handover_install_self());
        else printf("LAUNCHER: not installed: no display\n");
    }
    boot_handover_launcher_menu_up();
    services_menu_up();
    menu(d);
}
