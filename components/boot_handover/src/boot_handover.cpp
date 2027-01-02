#include "boot_handover.h"

#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_flash.h"
#include "esp_flash_partitions.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/wdt_hal.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "soc/rtc.h"

#include "fw_image_desc.h"
#include "power_gate.h"

using namespace boot_handover;

static const char *TAG = "boot_handover";

static constexpr const char *kNs = "launcher";
static constexpr size_t kSector = 4096;

/* ── The launcher's watchdog ─────────────────────────────────────────── */

/* The heartbeat to the STM comes from a timer and goes on while app_main
 * hangs, so the launcher has a watchdog of its own until its menu is up: the
 * RTC one, which a stuck interrupt or a dead scheduler cannot stop. */
static constexpr uint32_t kLauncherWatchdogS = 30;
static bool s_watchdog = false;

static void watchdog_arm()
{
    wdt_hal_context_t ctx;
    wdt_hal_init(&ctx, WDT_RWDT, 0, false);
    wdt_hal_write_protect_disable(&ctx);
    wdt_hal_config_stage(&ctx, WDT_STAGE0, kLauncherWatchdogS * rtc_clk_slow_freq_get_hz(),
                         WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_enable(&ctx);
    wdt_hal_write_protect_enable(&ctx);
    s_watchdog = true;
}

static void watchdog_feed()
{
    if (!s_watchdog) return;
    wdt_hal_context_t ctx = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_write_protect_disable(&ctx);
    wdt_hal_feed(&ctx);
    wdt_hal_write_protect_enable(&ctx);
}

static void watchdog_stop()
{
    if (!s_watchdog) return;
    wdt_hal_context_t ctx = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_write_protect_disable(&ctx);
    wdt_hal_feed(&ctx);
    wdt_hal_disable(&ctx);
    wdt_hal_write_protect_enable(&ctx);
    s_watchdog = false;
}

/* Launcher starts since the menu was last up, for one that dies before NVS
 * works. Noise after a power-up, hence the complement. */
RTC_NOINIT_ATTR static uint32_t s_rtcStarts, s_rtcStartsNot;

static void rtc_starts_set(uint32_t n)
{
    s_rtcStarts = n;
    s_rtcStartsNot = ~n;
}

/* ── Flash and NVS ───────────────────────────────────────────────────── */

static const esp_partition_t *slot_partition(uint8_t slot)
{
    return esp_partition_find_first(
        ESP_PARTITION_TYPE_APP,
        slot == 0 ? ESP_PARTITION_SUBTYPE_APP_OTA_0 : ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
}

/* What stands at `offset`, from the image's first bytes. */
static SlotImage image_at(uint32_t offset)
{
    SlotImage out;
    uint8_t head[FW_DESC_FILE_OFFSET + sizeof(fw_image_desc_t)];
    if (esp_flash_read(nullptr, head, offset, sizeof(head)) != ESP_OK) return out;
    esp_app_desc_t desc;
    fw_image_desc_t own;
    memcpy(&desc, head + FW_DESC_FILE_OFFSET - sizeof(desc), sizeof(desc));
    memcpy(&own, head + FW_DESC_FILE_OFFSET, sizeof(own));
    out.present = head[0] == ESP_IMAGE_HEADER_MAGIC;
    out.launcher = out.present && desc.magic_word == ESP_APP_DESC_MAGIC_WORD &&
                   (strncmp(desc.project_name, LAUNCHER_PROJECT_NAME, strlen(LAUNCHER_PROJECT_NAME)) == 0 ||
                    (own.magic == FW_DESC_MAGIC && own.desc_version == FW_DESC_VERSION &&
                     strncmp(own.kit_id, LAUNCHER_KIT_ID, sizeof(own.kit_id)) == 0));
    return out;
}

/* fw_slots.cpp's registry, read here without the rest of it. */
static constexpr const char *kRegistryNs = "fw_slots";
static constexpr uint8_t kRegistryConfirmed = 3, kRegistryRolledBack = 4;   // crosspad::FwSlotState

template <class Base>
class BoardPort : public Base {
public:
    bool readRecord(Record &out) override
    {
        out = Record{};
        nvs_handle_t h;
        const esp_err_t err = nvs_open(kNs, NVS_READONLY, &h);
        if (err == ESP_ERR_NVS_NOT_FOUND) return true;   // first time
        if (err != ESP_OK) return false;
        for (uint8_t i = 0; i < (uint8_t)Key::Count; ++i) {
            const Key k = (Key)i;
            uint16_t v;
            if (nvs_get_u16(h, keyName(k), &v) == ESP_OK) keySet(out, k, v);
        }
        nvs_close(h);
        return true;
    }

    bool writeKey(Key k, uint16_t value) override
    {
        nvs_handle_t h;
        if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
        esp_err_t err = nvs_set_u16(h, keyName(k), value);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) ESP_LOGE(TAG, "%s: %s", keyName(k), esp_err_to_name(err));
        return err == ESP_OK;
    }

    void readOtadata(uint8_t out[2][kOtaEntrySize]) override
    {
        memset(out, 0xFF, 2 * kOtaEntrySize);
        for (int i = 0; i < 2 && otadata_; ++i) esp_partition_read(otadata_, i * kSector, out[i], kOtaEntrySize);
    }

    bool eraseOtadata(int sector) override
    {
        return otadata_ && esp_partition_erase_range(otadata_, sector * kSector, kSector) == ESP_OK;
    }

    bool writeOtadata(int sector, const uint8_t entry[kOtaEntrySize]) override
    {
        uint8_t back[kOtaEntrySize];
        return eraseOtadata(sector) &&
               esp_partition_write(otadata_, sector * kSector, entry, kOtaEntrySize) == ESP_OK &&
               esp_partition_read(otadata_, sector * kSector, back, sizeof(back)) == ESP_OK &&
               memcmp(back, entry, sizeof(back)) == 0;
    }

    bool readTableEntry(size_t index, uint8_t out[kTableEntrySize]) override
    {
        return esp_flash_read(nullptr, out, kTableOffset + index * kTableEntrySize, kTableEntrySize) == ESP_OK;
    }

    bool verifyLauncher(uint32_t partitionSize) override
    {
        const esp_partition_pos_t pos = {.offset = kLauncherOffset, .size = partitionSize};
        esp_image_metadata_t meta;
        const int64_t start = esp_timer_get_time();
        const esp_err_t err = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &meta);
        ESP_LOGI(TAG, "launcher image: %s, %d ms", esp_err_to_name(err),
                 (int)((esp_timer_get_time() - start) / 1000));
        return err == ESP_OK;
    }

    bool launcherHeader() override { return image_at(kLauncherOffset).launcher; }

    [[noreturn]] void restart() override
    {
        /* Its program runs on through the restart, in memory the next image
         * uses for its own data. */
        power_gate_stop_ulp();
        rtc_starts_set(0);
        esp_restart();
    }

private:
    const esp_partition_t *otadata_ =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
};

using SlotPort = BoardPort<Port>;

class BoardLauncherPort : public BoardPort<LauncherPort> {
public:
    SlotImage slotImage(uint8_t slot) override
    {
        const esp_partition_t *p = slot_partition(slot);
        return p ? image_at(p->address) : SlotImage{};
    }

    bool slotConfirmed(uint8_t slot) override
    {
        uint8_t state = 0, stored[32];
        size_t len = sizeof(stored);
        nvs_handle_t h;
        if (nvs_open(kRegistryNs, NVS_READONLY, &h) != ESP_OK) return false;
        const bool read = nvs_get_u8(h, slot ? "b_state" : "a_state", &state) == ESP_OK &&
                          nvs_get_blob(h, slot ? "b_sha" : "a_sha", stored, &len) == ESP_OK && len == sizeof(stored);
        nvs_close(h);
        if (!read || state != kRegistryConfirmed) return false;
        /* The digest appended to the image: what the bootloader checks it
         * against in a moment, so it is not computed here too. */
        const esp_partition_t *p = slot_partition(slot);
        const esp_partition_pos_t pos = {.offset = p->address, .size = p->size};
        esp_image_metadata_t meta;
        return esp_image_get_metadata(&pos, &meta) == ESP_OK && meta.image.hash_appended &&
               memcmp(meta.image_digest, stored, sizeof(stored)) == 0;
    }

    void slotRolledBack(uint8_t slot) override
    {
        nvs_handle_t h;
        if (nvs_open(kRegistryNs, NVS_READWRITE, &h) != ESP_OK) return;
        nvs_set_u8(h, slot ? "b_state" : "a_state", kRegistryRolledBack);
        nvs_commit(h);
        nvs_close(h);
    }

    bool copyToLauncher(uint8_t slot, uint32_t partitionSize) override
    {
        const esp_partition_t *from = slot_partition(slot);
        const esp_partition_t *to =
            esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
        if (!from || !to || to->address != kLauncherOffset) return false;
        const esp_partition_pos_t pos = {.offset = from->address, .size = from->size};
        esp_image_metadata_t meta;
        if (esp_image_get_metadata(&pos, &meta) != ESP_OK) return false;
        const uint32_t bytes = copyBytes(meta.image_len, partitionSize < to->size ? partitionSize : to->size, kSector);
        if (!bytes) return false;

        auto *buf = static_cast<uint8_t *>(malloc(kSector));
        if (!buf) return false;
        const bool ok = copySectors(from, to, bytes / kSector, buf);
        free(buf);
        ESP_LOGI(TAG, "launcher copy, %u B: %s", (unsigned)meta.image_len, ok ? "done" : "failed");
        return ok;
    }

    bool programTable(size_t offset, const uint8_t *bytes, size_t len) override
    {
        uint8_t back[kTableEntrySize];
        return len <= sizeof(back) && esp_flash_write(nullptr, bytes, kTableOffset + offset, len) == ESP_OK &&
               esp_flash_read(nullptr, back, kTableOffset + offset, len) == ESP_OK && memcmp(back, bytes, len) == 0;
    }

private:
    static bool copySectors(const esp_partition_t *from, const esp_partition_t *to, size_t sectors, uint8_t *buf)
    {
        uint8_t back[256];
        if (esp_partition_erase_range(to, 0, kSector) != ESP_OK) return false;
        /* The first sector last: until then nothing there looks like an image. */
        for (size_t n = sectors; n-- > 0;) {
            const size_t at = n * kSector;
            if (esp_partition_read(from, at, buf, kSector) != ESP_OK ||
                esp_partition_erase_range(to, at, kSector) != ESP_OK ||
                esp_partition_write(to, at, buf, kSector) != ESP_OK)
                return false;
            for (size_t i = 0; i < kSector; i += sizeof(back)) {
                if (esp_partition_read(to, at + i, back, sizeof(back)) != ESP_OK ||
                    memcmp(back, buf + i, sizeof(back)) != 0)
                    return false;
            }
            watchdog_feed();
            vTaskDelay(1);
        }
        return true;
    }
};

/* ── Reset reasons ───────────────────────────────────────────────────── */

static Reset reset_of(esp_reset_reason_t r)
{
    switch (r) {
        case ESP_RST_POWERON:
        case ESP_RST_EXT:        return Reset::PowerOn;
        case ESP_RST_DEEPSLEEP:  return Reset::DeepSleep;
        case ESP_RST_SW:         return Reset::Software;
        case ESP_RST_BROWNOUT:
        case ESP_RST_PWR_GLITCH: return Reset::Brownout;
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
        case ESP_RST_CPU_LOCKUP: return Reset::Crash;
        default:                 return Reset::Unknown;
    }
}

static esp_reset_reason_t s_reason = ESP_RST_UNKNOWN;

esp_reset_reason_t boot_handover_reset_reason()
{
    return s_reason == ESP_RST_UNKNOWN ? esp_reset_reason() : s_reason;
}

/* ── A firmware in a slot ────────────────────────────────────────────── */

uint8_t boot_handover_self()
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    return p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0   ? 0
           : p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1 ? 1
                                                           : kNoSlot;
}

void boot_handover_slot_start(bool dark, uint8_t rolledBack)
{
    SlotPort port;
    const Reset reset = reset_of(esp_reset_reason());
    Record rec;
    if (reset == Reset::Software && port.readRecord(rec)) {
        switch ((Reset)rec.rr) {
            case Reset::PowerOn:   s_reason = ESP_RST_POWERON; break;
            case Reset::DeepSleep: s_reason = ESP_RST_DEEPSLEEP; break;
            case Reset::Brownout:  s_reason = ESP_RST_BROWNOUT; break;
            case Reset::Crash:     s_reason = ESP_RST_PANIC; break;
            default:               break;
        }
    }
    slotBoot(port, reset, boot_handover_self(), dark, rolledBack);
}

bool boot_handover_launcher_present()
{
    SlotPort port;
    return launcherPresent(port);
}

void boot_handover_slot_running()
{
    static const esp_timer_create_args_t args = {
        .callback = [](void *) {
            SlotPort port;
            slotGoodRun(port, boot_handover_self());
        },
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "good_run",
        .skip_unhandled_events = false,
    };
    esp_timer_handle_t timer;
    if (esp_timer_create(&args, &timer) == ESP_OK) esp_timer_start_once(timer, kGoodRunMs * 1000ULL);
}

void boot_handover_slot_power_off()
{
    SlotPort port;
    slotPowerOff(port, boot_handover_self());
}

bool boot_handover_to_launcher(Cause cause, uint8_t want)
{
    struct Job {
        Cause cause;
        uint8_t want;
        SemaphoreHandle_t done;
    } job = {cause, want, nullptr};
    static constexpr auto run = [](const Job &j) {
        SlotPort port;
        slotRequest(port, boot_handover_self(), j.cause, j.want);
    };
    if (esp_ptr_internal(pxTaskGetStackStart(nullptr))) {
        run(job);
        return false;   // it returned: there is no launcher
    }
    /* Flash writes assert on a stack in PSRAM. */
    job.done = xSemaphoreCreateBinary();
    if (!job.done) return false;
    if (xTaskCreatePinnedToCore([](void *arg) {
            run(*static_cast<Job *>(arg));
            xSemaphoreGive(static_cast<Job *>(arg)->done);
            vTaskDelete(nullptr);
        }, "handover", 5120, &job, 5, nullptr, tskNO_AFFINITY) == pdPASS)
        xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return false;
}

/* ── The launcher ────────────────────────────────────────────────────── */

static esp_err_t register_launcher()
{
    if (esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr)) return ESP_OK;
    return esp_partition_register_external(nullptr, kLauncherOffset, kLauncherSize, "launcher",
                                           ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
}

void boot_handover_launcher_begin()
{
    const uint32_t before = s_rtcStarts == ~s_rtcStartsNot ? s_rtcStarts : 0;
    const Reset reset = reset_of(esp_reset_reason());
    const uint32_t starts = reset == Reset::Brownout ? before : before + 1;
    rtc_starts_set(starts);
    watchdog_arm();
    ESP_ERROR_CHECK(register_launcher());
    /* One start more than the record allows: it is NVS that kills them. And
     * NVS is never erased here -- the record, the slot registry and the
     * firmware's settings are in it. */
    const uint8_t self = boot_handover_self();
    if (starts <= maxStarts(self)) {
        const esp_err_t err = nvs_flash_init();
        if (err != ESP_OK) ESP_LOGE(TAG, "NVS: %s", esp_err_to_name(err));
    }
    BoardLauncherPort port;
    launcherBegin(port, reset, self, starts > UINT8_MAX ? UINT8_MAX : (uint8_t)starts);
}

LauncherDecision boot_handover_launcher_decide(bool charge, bool wdKnown, uint16_t wd)
{
    BoardLauncherPort port;
    const LauncherContext ctx = {
        .reset = reset_of(esp_reset_reason()),
        .self = boot_handover_self(),
        .charge = charge,
        .wdKnown = wdKnown,
        .wd = wd,
    };
    return launcherDecide(port, ctx);
}

void boot_handover_launcher_menu_up()
{
    BoardLauncherPort port;
    launcherMenuUp(port);
    rtc_starts_set(0);
    watchdog_stop();
}

void boot_handover_launcher_off()
{
    BoardLauncherPort port;
    launcherOff(port);
    rtc_starts_set(0);
    watchdog_stop();
}

bool boot_handover_start_slot(uint8_t slot, StartBy by)
{
    BoardLauncherPort port;
    return launcherStart(port, slot, boot_handover_self(), by);
}

Install boot_handover_install_self()
{
    esp_ota_mark_app_valid_cancel_rollback();
    BoardLauncherPort port;
    const Install result = launcherInstallSelf(port, boot_handover_self());
    watchdog_stop();
    return result;
}
