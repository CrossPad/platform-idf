/* What crosspad-fw asks of this firmware (fw_host.h). */
#include "fw_host.h"

#include <atomic>

#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "NvsSettingsStore.hpp"
#include "cp_account.h"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "crosspad/status/CrosspadStatus.hpp"
#include "crosspad-gui/components/app_orchestrator.h"
#include "crosspad-sampler/logic/kit_load_task.hpp"
#include "crosspad-sampler/ui/kit_selector.hpp"
#include "fw_flow_overlay.h"
#include "host_info.h"
#include "kit_home.h"
#include "net_mode.h"
#include "song_sounds.h"
#include "usb_transfer.h"

#if CONFIG_CROSSPAD_SAMPLER_MARCEL
#include "crosspad/kit/IKitManager.hpp"
#include "crosspad/platform/PlatformServices.hpp"
#include "engine_handoff.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

extern crosspad::CrosspadStatus status;
extern void sample_player_port_yield_to_streamer(uint32_t weight);

/* main.cpp: the boot's kit scan has finished. The boot check waits for it:
 * the WiFi radio and the scan's file handles asked internal RAM for the same
 * moment, and newlib aborted on a FILE lock it could not have (kit_scan,
 * lock_init_generic, about one boot in five -- 2026-10-28). */
extern std::atomic<bool> g_kit_scan_done;
/* main.cpp: a boot that mounted no card has probed it once more. A card that
 * came up a second late was mounted by the hotplug probe and rescanned with
 * the boot check's radio up -- the same abort, in kit_rescan (2026-10-30). */
extern std::atomic<bool> g_sd_probed;

/* A kit load is a long run of guarded per-pad calls into the sample library;
 * stopping the engine between two of them tears the library down underneath
 * the loader. */
static const char *install_refusal()
{
    return crosspad_sampler::kit_load_task_is_loading() ? "kit loading" : nullptr;
}

#if CONFIG_CROSSPAD_SAMPLER_MARCEL
static const char *TAG = "fw_host";

static void reload_kit_async_cb(void *arg)
{
    crosspad_sampler::kit_load_task_start(false, static_cast<int>(reinterpret_cast<intptr_t>(arg)));
}

/* How hard reload_current_kit() tries to reach the LVGL thread. It runs on the
 * install task with nothing waiting on it, and the alternative to waiting is
 * silent pads until the user changes kit by hand — so a held display lock (a
 * long render, or a kit load of its own finishing) is worth sitting out. */
static constexpr int      kReloadAttempts   = 10;
static constexpr uint32_t kReloadRetryMs    = 100;
static constexpr uint32_t kReloadLockWaitMs = 3000;

/* marcel_engine_stop() is a DeInit plus an arena reset: the engine comes back
 * from marcel_engine_start() empty, with no samples on any pad. Every other
 * stop/start pair (SamplerPlatformPort.cpp) sits inside the kit reload loop, which puts them
 * back; here the reload has to be asked for. kit_load_task_start() must run on
 * the LVGL thread, hence the async hop — taken here through lvgl_port_lock()
 * + lv_async_call() rather than lv_async_call_locked(), whose void return
 * gives this no way to know the call was ever placed. */
static void reload_current_kit()
{
    auto *mgr = crosspad::getKitManager();
    if (!mgr) {
        ESP_LOGW(TAG, "no kit manager: the pads stay silent until the next kit change");
        return;
    }
    const int kitId = mgr->getCurrentKitId();
    if (kitId < 0) {
        ESP_LOGI(TAG, "no kit was current, nothing to reload after the engine restart");
        return;
    }

    ESP_LOGI(TAG, "reloading kit %d after the engine restart", kitId);
    void *arg = reinterpret_cast<void *>(static_cast<intptr_t>(kitId));
    for (int attempt = 0; attempt < kReloadAttempts; attempt++) {
        if (lvgl_port_lock(kReloadLockWaitMs)) {
            lv_async_call(reload_kit_async_cb, arg);
            lvgl_port_unlock();
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(kReloadRetryMs));
    }
    ESP_LOGE(TAG, "could not reach the LVGL thread in %d attempts: kit %d not reloaded, "
                  "the pads are silent until the next kit change", kReloadAttempts, kitId);
}

/* Whichever engine owns the sample-playback arena is the one to hand back
 * afterwards. A pitched kit leaves marcel_engine_running() false because its
 * bank, not the prebuilt streamer, holds the arena — starting marcel back up
 * in that case would tear the pitched bank out from under it, so only the call
 * that stopped it may start it again. */
static bool engine_pause()
{
    if (!marcel_engine_running()) return false;
    marcel_engine_stop();
    return true;
}

static void engine_resume()
{
    marcel_engine_start();
    reload_current_kit();
}
#endif

/* Background work runs only with the launcher in front: no app (so no
 * recording -- the Recorder and the Sequencer are apps), no kit selector (the
 * gate a kit-less Sampler or Sequencer opens, and the one an app opens over
 * itself, both with no running app), no kit loading (one asked for over CDC or
 * SysEx opens nothing, and a kit's copy beside the check's TLS session was
 * more PSRAM than there is), no firmware flow overlay, not in USB transfer or
 * network mode. getRunningApp() and kit_selector_is_open() are pointer reads,
 * the same kind APP_LIST makes from the CDC loop; kit_load_task_is_loading()
 * a flag. */
static bool launcher_in_front()
{
    return status.isGuiInitialised && !usb_transfer_active() && !net_mode_active() && !fw_flow_active() &&
           !crosspad_sampler::kit_selector_is_open() && !crosspad_sampler::kit_load_task_is_loading() &&
           crosspad_gui::AppOrchestrator::getInstance().getRunningApp() == nullptr;
}

/* A kit scan -- the boot's, or the rescan of a card mounted later -- or the
 * boot kit load after it is running, or a card-less boot has not probed the
 * card again yet: no background check takes the radio now. Nor between the
 * scan and that load, which the open song asks for a moment later and which
 * waits for a check already running (song_sounds.cpp): the kit came 6 s late.
 * Bounded, for a song whose sounds never load. */
static constexpr int64_t kBootSoundsWaitUs = 30 * 1000 * 1000;
static bool kits_settling()
{
    return !g_kit_scan_done.load() || !g_sd_probed.load() || crosspad_sampler::kit_load_task_is_loading() ||
           (CROSSPAD_FW_SAMPLE_ENGINE && song_sounds_pending() && esp_timer_get_time() < kBootSoundsWaitUs);
}

/* The home screen picked since this boot, for the boot that comes back here. */
static void note_home()
{
    kit_home::beforeSwitch(NvsSettingsStore::getInstance(), kit_home::running(),
                           (uint8_t)crosspad::CrosspadSettings::getInstance()->launcherStyle);
}

const FwHost fw_host = {
    .project = "CrossPad",
    .cardYield = sample_player_port_yield_to_streamer,
    .authHeader = cp_account_auth_header,
    .authRejected = cp_account_revoked,
    .installRefusal = install_refusal,
#if CONFIG_CROSSPAD_SAMPLER_MARCEL
    .enginePause = engine_pause,
    .engineResume = engine_resume,
#else
    /* The native engine plays on through an install: it holds no library a
     * DeInit could tear down, and it reads the card through the same pacing
     * every other reader does. */
    .enginePause = nullptr,
    .engineResume = nullptr,
#endif
    .beforeSwitch = note_home,
    .updateKit = nullptr,
    .updateVersion = nullptr,
    .idle = launcher_in_front,
    .settling = kits_settling,
    .noBackgroundChecks = net_mode_active,
    .latestChanged = host_info_set_latest,
    .catalogRetries = 0,
    .bulkCard = false,
    .keepConnectionMs = 0,
    .largeIcon = nullptr,
};
