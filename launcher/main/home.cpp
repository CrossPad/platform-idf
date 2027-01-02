#include "home.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "NvsSettingsStore.hpp"
#include "crosspad-gui/fw/fw_views_common.h"
#include "crosspad-gui/launcher/launcher_download.h"
#include "crosspad-gui/launcher/launcher_home.h"
#include "crosspad-gui/launcher/launcher_net.h"
#include "crosspad/fw/Semver.hpp"
#include "crosspad/pad/PadLedController.hpp"
#include "crosspad/settings/CrosspadSettings.hpp"
#include "fw_slots.h"
#include "fw_updater.h"
#include "fw_view_data.h"
#include "fw_view_service.h"
#include "home_model.hpp"
#include "lv_async_safe.h"
#include "prefs.h"
#include "services.h"
#include "stm32_hal_init.h"
#include "wifi_ui.h"

using namespace crosspad_gui;
using crosspad::compareVersionText;
using crosspad::FwSlotState;

static const char *TAG = "launcher";

static constexpr uint32_t kTickMs = 250;
static constexpr uint32_t kNoteMs = 1500;   // the page closes itself after 2 s
static constexpr size_t kFwMax = 2 + kFwLibMax;
static constexpr size_t kOptionsMax = 16;
static_assert(kFwMax <= kLauncherFwMax);

namespace {

/* A download or an install the page shows. */
struct Job {
    enum class Kind : uint8_t { None, Download, Install };
    Kind kind = Kind::None;
    LauncherFw fw{};            ///< whose; `newVersion` is the one that comes
    char pkg[FW_PKG_NAME_LEN] = {};   ///< Install: from the card
    char slot = 0;              ///< 0: a download to the card only
    bool thenStart = false;
    const char *note = nullptr; ///< thenStart: how to come back here from it
};

/* A row of an options page. The page's rows live as long as the page is on top. */
struct Option {
    void (*pressed)(const Option &) = nullptr;
    char kit[crosspad::kFwKitMax] = {};
    char version[crosspad::kFwPkgVersionMax] = {};
    char pkg[FW_PKG_NAME_LEN] = {};
    char slot = 0;
    uint8_t index = 0;          ///< its place on the page
    bool sure = false;          ///< pressed once
};

/* A package as rebuild() found it: the library's own copy goes with the next scan. */
struct Package {
    char name[FW_PKG_NAME_LEN];
    char kit[crosspad::kFwKitMax];
    char version[crosspad::kFwPkgVersionMax];
    char displayName[crosspad::kFwDisplayNameMax];
    bool community;
};

/* All of it in PSRAM; the LVGL thread's. */
struct Ui {
    LauncherFw fw[kFwMax];
    launcher::HomeRow rows[kFwMax];
    size_t count = 0;
    FwSlotInfo slots[2];
    Package packages[kFwLibMax];
    launcher::CardFw card[kFwLibMax];     ///< of `packages`, the same index
    size_t cardCount = 0;
    uint8_t lastGood = launcher::kNoSlot;
    uint8_t lastSlot = launcher::kNoSlot;
    Prefs prefs;
    LauncherUpdates updates = LauncherUpdates::Off;
    char network[33] = "";

    uint32_t libraryGen = 0, storeGen = 0;
    bool cardSeen = false;   // the library was read with the card there
    fwu_state_t updater = FWU_IDLE;
    uint32_t checkedAt = 0;      ///< lv_tick of the last check that worked, 0: none since boot
    launcher::CheckWatch checks;
    char checkNote[64] = "";     ///< why the last one brought nothing

    Job job;                     ///< the one that runs, or failed and may be tried again
    bool jobRuns = false;
    bool jobAsked = false;       ///< Install: app_main has not answered yet
    char jobWhy[FW_INSTALL_ERROR_LEN] = "";
    bool cancelLate = false;     ///< Download: asked to stop when it no longer could
    Job consent;                 ///< waits for a yes
    bool startAsked = false;
    char startSlot = 0;          ///< starts once its note has been read, at `startAt`
    uint32_t startAt = 0;

    Option options[kOptionsMax];
    struct {
        char kit[crosspad::kFwKitMax], version[crosspad::kFwPkgVersionMax];
        char sub[64];
        LauncherFw icon;
    } store[crosspad::kFwCatalogKits];   ///< the rows of "Get more apps"

    LauncherUpdateInfo info;     ///< as the page has it
    char infoChecked[32] = "", infoNote[64] = "";
};

Ui *s;
QueueHandle_t s_orders;
TaskHandle_t s_opener;

/* ---- small things ---- */

template <size_t N>
void copy(char (&out)[N], const char *text) { strlcpy(out, text, N); }

bool is_beta(const char *kit, void *) { return fw_updater_channel_beta(kit); }

bool installing()
{
    const FwInstallPhase p = fw_install_status().phase;
    return p == FwInstallPhase::Verifying || p == FwInstallPhase::Writing;
}

/* A slot is or will be written, or a firmware is about to start. */
bool busy()
{
    const fwu_state_t u = fw_updater_state();
    return s->jobRuns || s->startAsked || s->startSlot || installing() || u == FWU_DOWNLOADING || u == FWU_INSTALLING;
}

void close_page(void *) { launcher_page_close(); }

/* One line of news on a page of its own; its row leads back. */
void tell(const LauncherFw &fw, const char *what, const char *why)
{
    LauncherRow row;
    row.text = what;
    row.sub = why;
    row.pressed = close_page;
    launcher_options_open(fw, &row, 1);
}

LauncherFw made_up(const char *name)
{
    LauncherFw fw{};
    copy(fw.name, name);
    return fw;
}

/* ---- the model ---- */

bool model_now(LauncherModel &m)
{
    m.fw = s->fw;
    m.count = s->count;
    const bool online = wifi_ui_online();
    const LauncherUpdates updates = launcher::updatesState(s->updater, fw_updater_background_busy(), online, fw_updater_checked());
    const bool changed = updates != s->updates || strcmp(s->network, wifi_ui_network()) != 0;
    s->updates = updates;
    copy(s->network, wifi_ui_network());
    m.updates = updates;
    m.network = s->network;
    return changed;
}

/* The slots, the card and the catalog again, then the home. */
void rebuild()
{
    fw_slots_get(s->slots);
    const FwLibrarySnap *lib = fw_view_data_library();
    s->cardCount = 0;
    for (size_t i = 0; lib && i < lib->count; ++i) {
        const FwLibItem &it = lib->items[i];
        Package &p = s->packages[i];
        copy(p.name, it.name);
        copy(p.kit, it.kit);
        copy(p.version, it.version);
        copy(p.displayName, it.displayName);
        p.community = it.community;
        s->card[s->cardCount++] = {p.name, p.kit, p.version, p.displayName,
                                   it.complete && it.verdict == crosspad::FwPkgVerdict::Ok};
    }
    launcher::HomeInput in;
    in.slots = s->slots;
    in.card = s->card;
    in.cardCount = s->cardCount;
    in.store = fw_view_data_store();
    in.isBeta = is_beta;
    in.lastSlot = s->lastSlot;
    in.recent = s->prefs.recent;
    in.pads = s->prefs.pads;
    s->count = launcher::homeBuild(in, s->fw, s->rows, kFwMax);
    launcherAssignPads(s->fw, s->count);
    /* Kept only once the card has been read: before that, a pad of a firmware
     * on the card would go to another one for good. */
    if (lib && launcher::padsStore(s->prefs.pads, sizeof(s->prefs.pads), s->fw, s->count))
        home_post({Order::Kind::Save, 0, false, {}});
    LauncherModel m;
    model_now(m);
    if (launcher_home_is_open()) launcher_home_update(m);
}

int find(const char *kit) { return launcher::homeFind(s->fw, s->count, kit); }

bool community(const char *kit, const char *version)
{
    for (size_t i = 0; i < s->cardCount; ++i)
        if (!strcmp(s->packages[i].kit, kit) && !compareVersionText(s->packages[i].version, version))
            return s->packages[i].community;
    const crosspad::FwStore *store = fw_view_data_store();
    const crosspad::FwStoreKit *k = store ? crosspad::fwStoreFind(*store, kit) : nullptr;
    return k && k->tier == crosspad::FwTier::Community;
}

/* ---- downloads and installs ---- */

void job_run(bool openPage);

LauncherDownload job_state(char *why, size_t n)
{
    if (s->job.kind == Job::Kind::Install) {
        if (s->jobAsked) return launcher::installOf(FwInstallPhase::Verifying, 0, "");
        if (s->jobWhy[0]) return launcher::installOf(FwInstallPhase::Failed, 0, s->jobWhy);
        const FwInstallStatus st = fw_install_status();
        strlcpy(why, st.error, n);
        return launcher::installOf(st.phase, st.percent, why);
    }
    launcher::Job j{};
    char error[FWU_ERROR_LEN];
    fw_updater_error(error, sizeof(error));
    if (s->jobWhy[0]) copy(error, s->jobWhy);   // refused before it began
    j.state = s->jobWhy[0] ? FWU_FAILED : fw_updater_state();
    j.percent = fw_updater_progress();
    fw_updater_download_bytes(&j.done, &j.total);
    const FwInstallStatus st = fw_install_status();
    j.phase = st.phase;
    j.installPercent = st.percent;
    j.error = error;
    j.toCard = s->job.slot == 0;
    return launcher::downloadOf(j, why, n);
}

LauncherDownload job_now(char *why, size_t n)
{
    LauncherDownload d = job_state(why, n);
    d.note = s->job.note;
    return d;
}

bool start_slot(char slot, bool byItself)
{
    if (!s->startAsked) s->startAsked = home_post({Order::Kind::Start, slot, byItself, {}});
    return s->startAsked;
}

/* ---- a firmware that keeps the board ---- */

launcher::WayBack way_back(bool handsOver, const char *kit, char slot)
{
    fw_slots_get(s->slots);
    return launcher::wayBack(handsOver, kit, s->slots[slot == 'A' ? 1 : 0]);
}

launcher::WayBack way_back(char slot)
{
    fw_slots_get(s->slots);
    return way_back(fw_slot_hands_over(slot), s->slots[slot - 'A'].kit, slot);
}

/* What to know before a firmware that keeps the board starts; null: it hands over, nothing. */
const char *way_note(launcher::WayBack way)
{
    if (way == launcher::WayBack::Pad16) return "To return: hold pad 16 at power-on";
    if (way == launcher::WayBack::OwnApp) return "To return: use its Firmware app";
    return nullptr;
}

/* True, and said why: there would be no way back from it. */
bool way_refused(const LauncherFw &fw, char slot, launcher::WayBack way)
{
    if (way == launcher::WayBack::None) {
        tell(fw, "Not started", "No way back from it without CrossPad Studio");
        return true;
    }
    if (way != launcher::WayBack::MainFirst) return false;
    const char *main = s->slots[slot == 'A' ? 1 : 0].kit;
    const int m = find(main);
    char why[64];
    snprintf(why, sizeof(why), "The way back needs %s started once", launcherShortName(m >= 0 ? s->fw[m].name : main));
    tell(fw, "Not started", why);
    return true;
}

void start_noted(char slot)
{
    s->startSlot = slot;
    s->startAt = lv_tick_get() + kNoteMs;
}

/* False: not started, or not yet. */
bool start_asking(const LauncherFw &fw, char slot, bool byItself)
{
    const launcher::WayBack way = way_back(slot);
    if (way == launcher::WayBack::PowerUp) return start_slot(slot, byItself);
    if (byItself || way_refused(fw, slot, way)) return false;
    LauncherFw shown = fw;
    copy(shown.newVersion, fw.version);
    shown.version[0] = '\0';
    LauncherDownload d;
    d.stage = LauncherDownloadStage::Done;
    d.why = "Starting...";
    d.note = way_note(way);
    launcher_download_open({}, shown, d);
    start_noted(slot);
    return false;
}

void job_tick()
{
    if (s->startSlot && (int32_t)(lv_tick_get() - s->startAt) >= 0) {
        start_slot(s->startSlot, false);
        s->startSlot = 0;
    }
    if (!s->jobRuns) return;
    /* The page waits for the end of what it asked to stop; it goes on instead. */
    if (s->cancelLate) launcher_download_update(launcher::installOf(FwInstallPhase::Verifying, 0, ""));
    s->cancelLate = false;
    char why[96] = "";
    LauncherDownload d = job_now(why, sizeof(why));
    const bool done = d.stage == LauncherDownloadStage::Done, failed = d.stage == LauncherDownloadStage::Failed;
    if (done && s->job.thenStart && services_downloading()) return;   // the job's task is about to end
    const bool starts = done && s->job.thenStart;
    const launcher::WayBack way = starts ? way_back(s->job.slot) : launcher::WayBack::PowerUp;
    if (starts) s->job.note = way_note(way);
    if (starts) d.why = "Starting...";
    d.note = s->job.note;
    launcher_download_update(d);
    if (!done && !failed) return;
    s->jobRuns = false;
    fw_view_data_scan_library();
    rebuild();
    if (done) launcher_home_choose(s->job.fw.id);   // one press starts what was installed
    if (!starts) return;
    const Job job = s->job;
    if (way_refused(job.fw, job.slot, way)) return;
    if (job.note) start_noted(job.slot);
    else start_slot(job.slot, false);
}

void job_cancel(void *)
{
    s->cancelLate = !fw_updater_download_cancel();
}

void job_retry(void *)
{
    if (!busy()) return job_run(false);
    LauncherDownload d;
    d.stage = LauncherDownloadStage::Failed;
    d.why = "another firmware is being installed";
    launcher_download_update(d);
}

void job_run(bool openPage)
{
    s->jobRuns = true;
    s->jobWhy[0] = '\0';
    s->jobAsked = false;
    s->cancelLate = false;
    if (s->job.kind == Job::Kind::Install) {
        Order o{Order::Kind::Install, s->job.slot, false, {}};
        copy(o.text, s->job.pkg);
        s->jobAsked = home_post(o);
        if (!s->jobAsked) copy(s->jobWhy, "busy, try again");
    } else {
        char refusal[FWU_ERROR_LEN] = "";
        if (!fw_updater_download_start(s->job.fw.id, s->job.fw.newVersion, s->job.slot != 0, s->job.slot, refusal,
                                       sizeof(refusal)))
            copy(s->jobWhy, refusal[0] ? refusal : "busy");
    }
    char why[96] = "";
    if (!openPage) return launcher_download_update(job_now(why, sizeof(why)));
    LauncherDownloadHooks h;
    if (s->job.kind == Job::Kind::Download) h.cancel = job_cancel;
    h.retry = job_retry;
    launcher_download_open(h, s->job.fw, job_now(why, sizeof(why)));
}

void consent_yes(void *)
{
    s->job = s->consent;
    fw_view_data_ack_community(s->job.fw.id);
    launcher_page_close();
    if (!busy()) job_run(true);
}

/* A firmware of the community is asked about once, as everywhere else. */
void job_begin(const Job &job)
{
    if (busy()) return tell(job.fw, "Not now", "another firmware is being installed");
    if (!community(job.fw.id, job.fw.newVersion) || fw_view_data_community_ok(job.fw.id)) {
        s->job = job;
        return job_run(true);
    }
    s->consent = job;
    LauncherRow rows[2];
    rows[0].text = "Back";
    rows[0].sub = "Community code, not tested by CrossPad";
    rows[0].pressed = close_page;
    rows[1].text = "Install it";
    rows[1].pressed = consent_yes;
    launcher_options_open(job.fw, rows, 2);
}

/* The slot for it, or a page that says why there is none. */
char target_slot(const LauncherFw &fw, bool handsOver)
{
    fw_slots_get(s->slots);
    const launcher::Target t = launcher::installTarget(
        s->slots, s->lastGood, fw.id, handsOver && s->lastGood < 2 && fw_slot_hands_over((char)('A' + s->lastGood)));
    if (t.slot) return t.slot;
    char why[64] = "there is no slot to write it to";
    if (t.blocker) {
        const int b = find(t.blocker);
        snprintf(why, sizeof(why), "Start %s once, then try again", launcherShortName(b >= 0 ? s->fw[b].name : t.blocker));
    }
    tell(fw, "Not installed", why);
    return 0;
}

void install_package(const LauncherFw &fw, const char *version, const char *pkg, bool thenStart)
{
    Job j;
    j.kind = Job::Kind::Install;
    j.fw = fw;
    copy(j.fw.newVersion, version);
    copy(j.pkg, pkg);
    j.thenStart = thenStart;
    if (!(j.slot = target_slot(fw, fw_library_hands_over(pkg)))) return;
    if (thenStart) {
        const launcher::WayBack way = way_back(fw_library_hands_over(pkg), fw.id, j.slot);
        if (way_refused(fw, j.slot, way)) return;
        j.note = way_note(way);
    }
    job_begin(j);
}

/* `intoSlot`: download and install; else it only comes to the card. */
void download(const LauncherFw &fw, const char *version, bool intoSlot, bool thenStart)
{
    Job j;
    j.kind = Job::Kind::Download;
    j.fw = fw;
    copy(j.fw.newVersion, version);
    j.thenStart = thenStart;
    if (intoSlot && !(j.slot = target_slot(fw, false))) return;   // known only once it is on the card
    job_begin(j);
}

/* ---- the home's hooks ---- */

bool on_start(const LauncherFw &shown, bool byItself, void *)
{
    const int i = find(shown.id);
    if (i < 0) return false;
    const LauncherFw fw = s->fw[i];
    if (busy()) {
        if (!byItself) tell(fw, "Not now", "another firmware is being installed");
        return false;
    }
    if (s->rows[i].slot) return start_asking(fw, s->rows[i].slot, byItself);
    if (!byItself) install_package(fw, fw.version, fw.pkg, true);
    return false;
}

void on_update(const LauncherFw *shown, void *)
{
    const int i = shown ? find(shown->id) : -1;
    if (i < 0 || !s->fw[i].newVersion[0]) return;
    const LauncherFw fw = s->fw[i];
    if (s->rows[i].newPkg[0]) install_package(fw, fw.newVersion, s->rows[i].newPkg, false);
    else download(fw, fw.newVersion, fw.ready, false);
}

void on_reinstall(const LauncherFw &shown, void *)
{
    const LauncherFw fw = shown;
    for (size_t c = 0; c < s->cardCount; ++c)
        if (s->card[c].ok && !strcmp(s->card[c].kit, fw.id) && !compareVersionText(s->card[c].version, fw.version))
            return install_package(fw, fw.version, s->card[c].pkg, true);
    if (wifi_ui_online()) return download(fw, fw.version, true, true);
    tell(fw, "Not installed", "It is not on the SD card, and there is no Wi-Fi");
}

/* ---- a firmware's options ---- */

void option_pressed(void *user)
{
    const Option o = *static_cast<const Option *>(user);   // the page may go, and others come
    o.pressed(o);
}

void opt_start(const Option &o)
{
    const int i = find(o.kit);
    launcher_pages_close();
    if (i < 0) return;
    if (busy()) return tell(s->fw[i], "Not now", "another firmware is being installed");
    if (o.slot) start_asking(LauncherFw(s->fw[i]), o.slot, false);
    else install_package(LauncherFw(s->fw[i]), o.version, o.pkg, true);
}

void opt_update(const Option &o)
{
    const int i = find(o.kit);
    launcher_pages_close();
    if (i >= 0) on_update(&s->fw[i], nullptr);
}

void opt_pad(const Option &o)
{
    const int i = find(o.kit);
    if (i < 0) return;
    launcher::padNext(s->fw, s->count, (size_t)i);
    if (launcher::padsStore(s->prefs.pads, sizeof(s->prefs.pads), s->fw, s->count))
        home_post({Order::Kind::Save, 0, false, {}});
    char pad[4];
    snprintf(pad, sizeof(pad), "%u", s->fw[i].pad);
    launcher_page_set_value(o.index, pad);
    rebuild();
}

void opt_beta(const Option &o)
{
    const bool on = !fw_updater_channel_beta(o.kit);
    fw_updater_set_channel(o.kit, on);
    launcher_page_set_switch(o.index, on);
    rebuild();
}

bool named_by_slot(const char *pkg) { return !strcmp(s->slots[0].package, pkg) || !strcmp(s->slots[1].package, pkg); }

void opt_delete(const Option &o)
{
    if (!o.sure) {
        s->options[o.index].sure = true;
        return launcher_page_set_value(o.index, "Press again");
    }
    launcher_pages_close();
    if (busy()) return;
    for (size_t c = 0; c < s->cardCount; ++c)
        if (!strcmp(s->card[c].kit, o.kit) && !named_by_slot(s->card[c].pkg))
            fw_view_data_remove(s->card[c].pkg, s->slots[0].package, s->slots[1].package);
}

void on_options(const LauncherFw &shown, void *)
{
    const int at = find(shown.id);
    if (at < 0) return;
    const LauncherFw fw = s->fw[at];
    const launcher::HomeRow row = s->rows[at];
    LauncherRow rows[kOptionsMax];
    char text[kOptionsMax][48];
    size_t n = 0;
    auto add = [&](void (*pressed)(const Option &), const char *label, const char *value) -> Option & {
        const size_t i = n < kOptionsMax ? n++ : kOptionsMax - 1;
        Option &o = s->options[i];
        o = {};
        o.pressed = pressed;
        copy(o.kit, fw.id);
        o.index = (uint8_t)i;
        copy(text[i], label);
        rows[i] = {};
        rows[i].text = text[i];
        rows[i].value = value;
        rows[i].pressed = option_pressed;
        rows[i].user = &o;
        return o;
    };

    Option &start = add(opt_start, "Start", fw.version);
    start.slot = row.slot;
    copy(start.version, fw.version);
    copy(start.pkg, fw.pkg);
    if (fw.newVersion[0]) {
        add(opt_update, "Update", fw.newVersion);
        rows[n - 1].badge = true;
    }
    /* The others there are: in the second slot, then on the card. */
    char label[48];
    for (const FwSlotInfo &slot : s->slots) {
        if (!launcher::holdsImage(slot) || slot.label == row.slot || strcmp(slot.kit, fw.id)) continue;
        snprintf(label, sizeof(label), "Start %s", slot.version);
        Option &o = add(opt_start, label, slot.state == FwSlotState::RolledBack ? "did not start" : "ready");
        o.slot = slot.label;
    }
    size_t onCard = 0, cardRows = 0;
    for (size_t c = 0; c < s->cardCount; ++c) {
        const launcher::CardFw &p = s->card[c];
        if (strcmp(p.kit, fw.id)) continue;
        if (!named_by_slot(p.pkg)) ++onCard;
        bool there = !p.ok || !compareVersionText(p.version, fw.version) || !strcmp(p.pkg, row.newPkg);
        for (const FwSlotInfo &slot : s->slots)
            there |= launcher::holdsImage(slot) && !strcmp(slot.kit, fw.id) && !compareVersionText(slot.version, p.version);
        if (there || cardRows == 6) continue;
        ++cardRows;
        snprintf(label, sizeof(label), "Start %s", p.version);
        Option &o = add(opt_start, label, "on card");
        copy(o.version, p.version);
        copy(o.pkg, p.pkg);
    }
    char pad[4];
    snprintf(pad, sizeof(pad), fw.pad ? "%u" : "-", fw.pad);
    add(opt_pad, "Pad", pad);
    const crosspad::FwStore *store = fw_view_data_store();
    if (store && crosspad::fwStoreFind(*store, fw.id)) {
        add(opt_beta, "Beta versions", nullptr);
        rows[n - 1].toggle = fw_updater_channel_beta(fw.id) ? LauncherSwitch::On : LauncherSwitch::Off;
    }
    char versions[16];
    if (onCard) {
        snprintf(versions, sizeof(versions), onCard == 1 ? "%u version" : "%u versions", (unsigned)onCard);
        add(opt_delete, "Delete from the card", versions);
    }
    launcher_options_open(fw, rows, n);
}

/* ---- Store ---- */

void on_updates(void *);

void store_pressed(void *user)
{
    /* By name: the catalog may have been loaded again since the page opened. */
    const auto &row = s->store[(uintptr_t)user];
    const crosspad::FwStore *store = fw_view_data_store();
    const crosspad::FwStoreKit *k = store ? crosspad::fwStoreFind(*store, row.kit) : nullptr;
    LauncherFw fw = made_up(k ? k->displayName : row.kit);
    copy(fw.id, row.kit);
    launcher_pages_close();   // it ends on the home, not on a list that still offers it
    fw_slots_get(s->slots);
    download(fw, row.version, launcher::downloadSlot(s->slots, s->lastGood, fw.id) != 0, false);
}

void on_store(void *)
{
    const crosspad::FwStore *store = fw_view_data_store();
    launcher::StoreRow found[crosspad::kFwCatalogKits];
    const size_t n = store ? launcher::storeRows(*store, s->fw, s->count, is_beta, found, crosspad::kFwCatalogKits) : 0;
    LauncherRow rows[crosspad::kFwCatalogKits];
    bool community = false;
    for (size_t i = 0; i < n; ++i) {
        const crosspad::FwStoreKit &k = store->kits[found[i].kit];
        const crosspad::FwStoreVersion &v = k.versions[found[i].version];
        auto &row = s->store[i];
        copy(row.kit, k.kit);
        copy(row.version, v.version);
        row.icon = made_up(k.displayName);
        copy(row.icon.id, k.kit);            // of the icons a check left on the card
        copy(row.icon.version, v.version);
        char size[16];
        fw_format_mb(v.bytes, size, sizeof(size));
        const bool theirs = k.tier == crosspad::FwTier::Community;   // they come last, and say whose they are
        if (theirs && k.author[0]) snprintf(row.sub, sizeof(row.sub), "%s  -  %s", k.author, size);
        else copy(row.sub, size);
        rows[i].text = k.displayName;
        rows[i].value = row.version;
        rows[i].sub = row.sub;
        rows[i].icon = &row.icon;
        rows[i].hint = "Press: download";
        if (!i || theirs != community) rows[i].heading = theirs ? "From the community" : "From CrossPad";
        community = theirs;
        rows[i].pressed = store_pressed;
        rows[i].user = (void *)(uintptr_t)i;
    }
    const LauncherFw title = made_up("Get more apps");
    if (n) return launcher_options_open(title, rows, n);
    if (store) return tell(title, "Nothing new", "Everything there is, is on this CrossPad");
    rows[0] = {};
    rows[0].text = "No list yet";
    rows[0].sub = "It comes with a check for updates";
    rows[0].pressed = [](void *) {
        launcher_page_close();
        on_updates(nullptr);
    };
    launcher_options_open(title, rows, 1);
}

/* ---- Updates ---- */

void info_fill(LauncherUpdateInfo &info, char (&checked)[32], char (&note)[64])
{
    info = {};
    info.online = wifi_ui_online();
    info.automatic = fw_updater_boot_check();
    for (size_t i = 0; i < s->count; ++i) info.beta |= fw_updater_channel_beta(s->fw[i].id);
    const int32_t minutes = s->checkedAt ? (int32_t)(lv_tick_elaps(s->checkedAt) / 60000) : -1;
    launcher::checkedText(fw_updater_last_check(), minutes, checked, sizeof(checked));
    if (fw_updater_checked() && checked[0]) info.checked = checked;
    copy(note, s->checkNote);
    if (note[0]) info.note = note;
    info.launcherVersion = esp_app_get_description()->version;
}

void updates_tick()
{
    LauncherUpdateInfo info;
    char checked[32], note[64];
    info_fill(info, checked, note);
    if (info.online == s->info.online && info.automatic == s->info.automatic && info.beta == s->info.beta &&
        !strcmp(checked, s->infoChecked) && !strcmp(note, s->infoNote)) return;
    launcher_updates_update(info);   // nothing without the page
    info_fill(s->info, s->infoChecked, s->infoNote);
}

void on_check(void *)
{
    char refusal[FWU_ERROR_LEN];
    s->checkNote[0] = '\0';
    if (!fw_updater_check_start(refusal, sizeof(refusal))) {
        ESP_LOGW(TAG, "check refused: %s", refusal);
        launcher::errorWords(refusal, s->checkNote, sizeof(s->checkNote));
    }
    updates_tick();
}

void on_updates(void *)
{
    LauncherUpdatesHooks h;
    h.update = on_update;
    h.check = on_check;
    h.automatic = [](bool on, void *) {
        fw_updater_set_boot_check(on);
        updates_tick();
    };
    h.beta = [](bool on, void *) {   // the updater keeps it for each kit; one switch sets them all
        for (size_t i = 0; i < s->count; ++i) fw_updater_set_channel(s->fw[i].id, on);
        rebuild();
        updates_tick();
    };
    info_fill(s->info, s->infoChecked, s->infoNote);
    launcher_updates_open(h, s->info);
}

/* ---- Settings ---- */

constexpr uint8_t kSteps = 5;
enum : size_t { kSetScreen, kSetPads, kSetVersion, kSetOff, kSetRows };

uint8_t screen_pct() { return crosspad::CrosspadSettings::getInstance()->LCDbrightness; }
uint8_t pads_pct()
{
    return (uint8_t)((crosspad::CrosspadSettings::getInstance()->RGBbrightness * 100 + crosspad::kPadBrightnessMax / 2) /
                     crosspad::kPadBrightnessMax);
}
uint8_t next_step(uint8_t pct) { return pct >= 100 ? 100 / kSteps : (uint8_t)((pct / (100 / kSteps) + 1) * (100 / kSteps)); }
void pct_text(char (&out)[8], uint8_t pct) { snprintf(out, sizeof(out), "%u %%", pct); }

void set_screen(void *)
{
    auto *cfg = crosspad::CrosspadSettings::getInstance();
    cfg->LCDbrightness = next_step(cfg->LCDbrightness);
    NvsSettingsStore::getInstance().saveU8("cfg_display", "brightness", cfg->LCDbrightness);
    stm32_hal_set_brightness(cfg->LCDbrightness);
    char value[8];
    pct_text(value, screen_pct());
    launcher_page_set_value(kSetScreen, value);
}

void set_pads(void *)
{
    auto *cfg = crosspad::CrosspadSettings::getInstance();
    cfg->RGBbrightness = (uint8_t)(next_step(pads_pct()) * crosspad::kPadBrightnessMax / 100);
    NvsSettingsStore::getInstance().saveU8("cfg_rgb", "brightness", cfg->RGBbrightness);
    crosspad::getPadLedController().setBrightness(cfg->RGBbrightness);
    char value[8];
    pct_text(value, pads_pct());
    launcher_page_set_value(kSetPads, value);
}

void on_setup(void *)
{
    char screen[8], pads[8];
    pct_text(screen, screen_pct());
    pct_text(pads, pads_pct());
    LauncherRow rows[kSetRows];
    rows[kSetScreen].text = "Screen brightness";
    rows[kSetScreen].value = screen;
    rows[kSetScreen].pressed = set_screen;
    rows[kSetPads].text = "Pad brightness";
    rows[kSetPads].value = pads;
    rows[kSetPads].pressed = set_pads;
    rows[kSetVersion].text = "Launcher";
    rows[kSetVersion].value = esp_app_get_description()->version;
    rows[kSetOff].text = "Turn off";
    rows[kSetOff].pressed = [](void *) { home_post({Order::Kind::PowerOff, 0, false, {}}); };
    launcher_setup_open(rows, kSetRows);
}

/* ---- the timer ---- */

void tick(lv_timer_t *)
{
    wifi_ui_tick();

    const bool background = fw_updater_background_busy();   // before the state: it ends after its result is out
    const fwu_state_t was = s->updater, now = fw_updater_state();
    s->updater = now;
    using End = launcher::CheckWatch::End;
    const End end = s->checks.step(now, background, fw_updater_last_check(), wifi_ui_online());
    if (end == End::Worked) {
        s->checkedAt = lv_tick_get() | 1;
        s->checkNote[0] = '\0';
        fw_view_data_load_store();   // the state may be what it was
    } else if (end == End::Failed) {
        char error[FWU_ERROR_LEN];
        fw_updater_error(error, sizeof(error));
        launcher::errorWords(error, s->checkNote, sizeof(s->checkNote));
    } else if (end == End::Unfinished) {
        copy(s->checkNote, "did not finish  -  press to try again");
    }
    if (was != now) {
        fw_view_data_load_store();
        if (was == FWU_DOWNLOADING || was == FWU_INSTALLING) fw_view_data_scan_library();
    }
    if (!s->cardSeen && services_card()) {
        s->cardSeen = true;
        fw_view_data_scan_library();
        fw_view_data_load_store();
    }
    if (was != now || s->libraryGen != fw_view_data_library_gen() || s->storeGen != fw_view_data_store_gen()) {
        s->libraryGen = fw_view_data_library_gen();
        s->storeGen = fw_view_data_store_gen();
        rebuild();
    }
    LauncherModel m;
    if (model_now(m)) launcher_home_update(m);
    job_tick();
    updates_tick();
}

LauncherCause cause_of(boot_handover::Cause c)
{
    return c == boot_handover::Cause::Watchdog ? LauncherCause::Hung : LauncherCause::Crashed;
}

} // namespace

/* What the launcher has none of: crosspad-gui's own Firmware views and network mode. */
static const FwViewHost kViewHost = {
    .flowActive = [] { return false; },
    .flowInstallAndRestart = [](const char *, bool) { return false; },
    .flowSwitchAndRestart = [](bool) { return false; },
    .networkMode = [] { return false; },
    .offerNetworkMode = [](FwNetTab, lv_group_t *) {},
};

/* On LVGL's task: its stack is made for building screens. */
static void open_on_lvgl(void *arg)
{
    using boot_handover::Outcome;
    boot_handover::LauncherDecision &d = *static_cast<boot_handover::LauncherDecision *>(arg);
    fw_view_service_install(kViewHost);
    rebuild();

    LauncherHooks h;
    h.start = on_start;
    h.options = on_options;
    h.reinstall = on_reinstall;
    h.store = on_store;
    h.updates = on_updates;
    h.wifi = [](void *) { wifi_ui_open(); };
    h.setup = on_setup;
    h.getView = [](void *) { return launcherViewFromStored(s->prefs.view); };
    h.setView = [](LauncherView view, void *) {
        s->prefs.view = (uint8_t)view;
        home_post({Order::Kind::Save, 0, false, {}});
    };
    /* The countdown's is the row's slot, which holds a newer version sometimes. */
    for (size_t i = 0; d.outcome == Outcome::MenuCountdown && i < s->count; ++i)
        if (s->fw[i].lastUsed && s->rows[i].slot && !fw_slot_hands_over(s->rows[i].slot)) d.outcome = Outcome::MenuWaiting;
    LauncherBegin begin;
    begin.how = d.outcome == Outcome::MenuCountdown ? LauncherOpened::PowerUp
              : d.outcome == Outcome::DidNotStart   ? LauncherOpened::DidNotStart
                                                    : LauncherOpened::FromFirmware;
    LauncherModel m;
    model_now(m);
    launcher_home_open(lv_screen_active(), h, begin, m);
    if (d.outcome == Outcome::DidNotStart && d.slot < 2) {
        const char *kit = s->slots[d.slot].kit;
        launcher_failed_open(kit[0] ? kit : d.slot ? "slot-b" : "slot-a", cause_of(d.cause));
    } else if (d.want == 1) {
        on_updates(nullptr);
    }
    /* The home has opened the card's data; the answers come with the timer. */
    s->cardSeen = services_card();
    fw_view_data_scan_library();
    fw_view_data_load_store();
    lv_timer_create(tick, kTickMs, nullptr);
    lv_refr_now(nullptr);   // drawn before the light goes on
    xTaskNotifyGive(s_opener);
}

void home_open(boot_handover::LauncherDecision &d)
{
    using boot_handover::Outcome;
    s_orders = xQueueCreate(8, sizeof(Order));
    s = new (heap_caps_malloc(sizeof(Ui), MALLOC_CAP_SPIRAM)) Ui;
    s->lastGood = d.rec.lastGood;
    s->lastSlot = d.outcome == Outcome::MenuCountdown || d.outcome == Outcome::DidNotStart ? d.slot : d.rec.lastGood;
    prefs_load(s->prefs);
    fw_slots_get(s->slots);
    if (d.rec.lastGood < 2 &&
        launcher::recentTouch(s->prefs.recent, sizeof(s->prefs.recent), s->slots[d.rec.lastGood].kit))
        prefs_save(s->prefs);
    s_opener = xTaskGetCurrentTaskHandle();
    lv_async_call_locked(open_on_lvgl, &d);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

bool home_post(const Order &o)
{
    if (xQueueSend(s_orders, &o, 0) == pdTRUE) return true;
    ESP_LOGW(TAG, "order %u lost: the queue is full", (unsigned)o.kind);
    return false;
}

bool home_order(Order &out, uint32_t waitMs) { return xQueueReceive(s_orders, &out, pdMS_TO_TICKS(waitMs)) == pdTRUE; }

void home_starting()
{
    lvgl_port_lock(0);
    s->startAsked = true;
    lvgl_port_unlock();
}

bool home_press(const char *kit)
{
    lvgl_port_lock(0);
    const int i = find(kit);
    if (i >= 0) on_start(LauncherFw(s->fw[i]), false, nullptr);
    lvgl_port_unlock();
    return i >= 0;
}

void home_start_failed(const char *why)
{
    lvgl_port_lock(0);
    s->startAsked = false;
    if (!s->jobRuns) {   // refused because of a job, whose page goes on
        launcher_pages_close();
        launcher_home_resume();
        tell(made_up("Not started"), "It did not start", why);
    }
    lvgl_port_unlock();
}

void home_install_answer(bool started, const char *why)
{
    lvgl_port_lock(0);
    s->jobAsked = false;
    if (!started) copy(s->jobWhy, why && why[0] ? why : "refused");
    lvgl_port_unlock();
}

void home_save()
{
    Prefs p;
    lvgl_port_lock(0);
    p = s->prefs;
    lvgl_port_unlock();
    prefs_save(p);
}

void home_touched()
{
    lvgl_port_lock(0);
    launcher_home_input();
    lvgl_port_unlock();
}
