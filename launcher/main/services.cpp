#include "services.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "EspEventBus.hpp"
#include "NvsSettingsStore.hpp"
#include "bsp_sdmmc.h"
#include "bsp_worker.h"
#include "crosspad/platform/PlatformServices.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "crosspad/status/CrosspadStatus.hpp"
#include "fw_slots.h"
#include "fw_updater.h"
#include "home_model.hpp"
#include "wifi_creds.h"

extern crosspad::CrosspadStatus status;

static const char *TAG = "launcher";

/* Longer than a connection that does not come up is waited for (fw_http.h). */
static constexpr int kStopWaitMs = 4500;

/* A board with no firmware in its slots gets the one it is sold with. */
static char s_kit[sizeof(FwSlotInfo::kit)] = "full";
static char s_version[sizeof(FwSlotInfo::version)] = "0.0.0";

const char *services_kit() { return s_kit; }
const char *services_version() { return s_version; }

static bsp_worker_job_t *s_cardJob;

/* A card that did not answer at power-up often does a moment later; Studio's
 * sd_hotplug_job asks again in the same steps. */
static uint32_t card_job(void *)
{
    static uint32_t wait = 1000;
    if (bsp_sdcard_mount() != ESP_OK) return wait = wait < 15000 ? wait * 2 : 30000;
    ESP_LOGW(TAG, "the card is there now");   // W: the launcher is built without I
    status.sdCardDetected = true;   // the home reads the library again
    bsp_worker_remove(s_cardJob);
    return 0;
}

bool services_card() { return status.sdCardDetected; }

void services_start(uint8_t last)
{
    /* NvsSettingsStore::init() erases an NVS that does not start. A launcher
     * never does: the settings and the networks of every firmware are in it. */
    const bool nvs = nvs_flash_init() == ESP_OK;
    if (nvs) {
        NvsSettingsStore::getInstance().init();
        crosspad::CrosspadSettings::getInstance()->loadFrom(NvsSettingsStore::getInstance());
    } else {
        ESP_LOGE(TAG, "NVS does not start: nothing is saved");
    }

    static crosspad::EspEventBus bus({
        .queueSize = 16,
        .taskName = "crosspad_events",
        .taskPriority = 4,
        .taskStackSize = 4096,
        .taskCoreId = 1,
    });
    bus.init();
    crosspad::getPlatformServices().eventBus = &bus;

    status.sdCardDetected = bsp_sdcard_mount_ex(true) == ESP_OK;
    if (!status.sdCardDetected) ESP_LOGW(TAG, "no card yet: no library, nothing to download to");

    fw_slots_init();
    FwSlotInfo slots[2];
    fw_slots_get(slots);
    const uint8_t of = launcher::updatesSlot(slots, last);
    if (of < 2) {
        strlcpy(s_kit, slots[of].kit, sizeof(s_kit));
        strlcpy(s_version, slots[of].version, sizeof(s_version));
    }
    wifi_creds_init();
    fw_updater_init();
    if (!status.sdCardDetected) s_cardJob = bsp_worker_add("card", 1000, card_job, nullptr);
    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_worker_start());
}

void services_menu_up()
{
    status.isGuiInitialised = true;
    fw_updater_hold_checks(false);
    fw_updater_launcher_ready();
}

bool services_downloading()
{
    const FwInstallPhase phase = fw_install_status().phase;   // one from the card runs without the updater
    if (phase == FwInstallPhase::Verifying || phase == FwInstallPhase::Writing) return true;
    return fw_updater_busy() && !fw_updater_background_busy() && fw_updater_state() != FWU_CHECKING;
}

void services_stop()
{
    status.isGuiInitialised = false;
    fw_updater_hold_checks(true);
    /* The restart switches Wi-Fi off under a request that is still open. */
    int waited = 0;
    for (; waited < kStopWaitMs && fw_updater_busy(); waited += 20) vTaskDelay(pdMS_TO_TICKS(20));
    if (waited) ESP_LOGI(TAG, "the check %s after %d ms", fw_updater_busy() ? "still runs" : "ended", waited);
}
