// The update checks and downloads (components/crosspad-fw/fw_updater.cpp) over
// fakes at its seams. A task runs inside the call that creates it, so a fake
// seam can call the updater's API while the job is at that step.
// The updater's state is the process's own: run through ctest, a process a case.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "bsp_worker.h"
#include "crosspad/event/SyncEventBus.hpp"
#include "crosspad/net/WifiTypes.hpp"
#include "crosspad/pad/PadManager.hpp"
#include "esp_app_desc.h"
#include "freertos/task.h"
#include "fw_catalog.h"
#include "fw_download.h"
#include "fw_host.h"
#include "fw_http.h"
#include "fw_image_desc.h"
#include "fw_library.h"
#include "fw_slots.h"
#include "fw_store_files.h"
#include "fw_updater.h"
#include "wifi_link.h"

namespace {

const std::string kKit = "full";
const std::string kNew = "1.3.0";
constexpr uint32_t kBin = 3000000, kAssets = 500000, kIcon = 6924;
constexpr uint32_t kSum = kBin + kAssets + kIcon;
constexpr uint32_t kHalf = kSum / 2;

struct Seen {
    std::string seam;
    fwu_state_t state;
};

struct World {
    std::vector<Seen> log;
    std::function<void(const std::string&)> at = [](const std::string&) {};
    bool wholeOnCard = false;
    bool linkUp = true;
    bool taskFails = false;
    bool deferTask = false;
    bool idle = false;
    TaskFunction_t deferred = nullptr;
    FwCatalogFetch fetch = FwCatalogFetch::Ok;
    bool recent = false;      // the catalog of a moment ago is on the card
    FwDlResult recentDownload = FwDlResult::Ok;   // the first download after it
    std::string recentHas = kNew;
    int noAnswers = 0;   // the first so many requests get none
    int fetches = 0;
    FwDlResult download = FwDlResult::Ok;
    bool fetchToldToStop = false;
    int acquires = 0, releases = 0, installs = 0, downloads = 0, waits = 0;
};
World w;

void seam(const std::string& name) {
    w.log.push_back({name, fw_updater_state()});
    w.at(name);
}

std::string error() {
    char e[FWU_ERROR_LEN];
    fw_updater_error(e, sizeof e);
    return e;
}

struct Bytes {
    uint32_t done, total;
    bool operator==(const Bytes& o) const { return done == o.done && total == o.total; }
};
Bytes bytes() {
    Bytes b{~0u, ~0u};
    fw_updater_download_bytes(&b.done, &b.total);
    return b;
}

crosspad::SyncEventBus s_bus;
crosspad::PadManager s_pads;

}  // namespace

// ── the seams of fw_updater.cpp ──
namespace crosspad {
IEventBus& getEventBus() { return s_bus; }
PadManager& getPadManager() { return s_pads; }
}

static const fw_image_desc_t s_desc = {FW_DESC_MAGIC, FW_DESC_VERSION, 2, 0, "full", {}};
const fw_image_desc_t* fw_image_desc_running(void) { return &s_desc; }
extern "C" const esp_app_desc_t* esp_app_get_description(void) {
    static const esp_app_desc_t app = {"1.0.0"};
    return &app;
}
int64_t esp_timer_get_time(void) { return 1000000; }

static bool host_idle() { return w.idle; }
static FwHost test_host() {
    FwHost h = {};
    h.project = "CrossPad";
    h.idle = host_idle;
    h.catalogRetries = 2;
    return h;
}
extern const FwHost fw_host = test_host();

BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char* name, uint32_t, void* arg, UBaseType_t,
                                           TaskHandle_t*, BaseType_t, uint32_t) {
    if (std::strcmp(name, "fw_upd") == 0) {
        if (w.taskFails) return pdFALSE;
        if (w.deferTask) {
            w.deferred = fn;
            return pdPASS;
        }
    }
    if (std::strcmp(name, "fw_upd_inst") == 0) seam("spawn_install");
    fn(arg);
    return pdPASS;
}

static uint32_t (*s_idleFn)(void*);
bsp_worker_job_t* bsp_worker_add(const char*, uint32_t, bsp_worker_fn fn, void*) {
    static int job;
    s_idleFn = fn;
    return reinterpret_cast<bsp_worker_job_t*>(&job);
}

bool wifi_link_acquire(const char*) {
    ++w.acquires;
    seam("acquire");
    return true;
}
void wifi_link_release(void) {
    ++w.releases;
    seam("release");
}
bool wifi_link_wait_up(uint32_t) {
    ++w.waits;
    seam("wait_up");
    return w.linkUp;
}
uint8_t wifi_link_state(void) { return static_cast<uint8_t>(crosspad::WifiLinkState::Connecting); }
uint8_t wifi_link_fail(void) { return static_cast<uint8_t>(crosspad::WifiFail::None); }

const char* fw_catalog_fetch_name(FwCatalogFetch r) { return r == FwCatalogFetch::Network ? "network" : "other"; }
FwHttpKeep::~FwHttpKeep() = default;
static void catalog(crosspad::FwCatalog& out, const std::string& version);
FwCatalogFetch fw_catalog_fetch(const char*, crosspad::FwCatalog& out, int64_t* checkedAt, bool (*cancel)(),
                                FwHttpKeep*) {
    ++w.fetches;
    seam("fetch");
    if (w.noAnswers > 0) {
        --w.noAnswers;
        return FwCatalogFetch::Network;
    }
    if (cancel && cancel()) {
        w.fetchToldToStop = true;
        return FwCatalogFetch::Cancelled;
    }
    catalog(out, kNew);
    *checkedAt = 1800000000;
    seam("fetch:answered");
    return w.fetch;
}
static void catalog(crosspad::FwCatalog& out, const std::string& version) {
    out = {};
    out.kitCount = 1;
    std::snprintf(out.kits[0].kit, sizeof out.kits[0].kit, "%s", kKit.c_str());
    out.kits[0].count = 1;
    crosspad::FwCatalogVersion& v = out.kits[0].versions[0];
    std::snprintf(v.version, sizeof v.version, "%s", version.c_str());
    v.bin.size = kBin;
    v.assets.size = kAssets;
    v.icon.size = kIcon;
}
bool fw_catalog_recent(const char*, crosspad::FwCatalog& out) {
    if (!w.recent) return false;
    catalog(out, w.recentHas);
    return true;
}

/* As the board's: a press before the last byte ends it as a lost network. */
FwDlResult fw_download_run(const char*, const char*, const crosspad::FwCatalogVersion&, FwDlProgress& progress,
                           const char*, const char*, const FwDlCancel& cancel, FwHttpKeep&) {
    ++w.downloads;
    progress.total.store(kSum);
    progress.done.store(kHalf);
    seam("run");
    if (cancel.asked()) return FwDlResult::Network;
    progress.done.store(kSum);
    seam("run:end");
    return w.recent && w.downloads == 1 ? w.recentDownload : w.download;
}
bool fw_download_verify_on_card(const char*, const char*) {
    seam("verify");
    return w.wholeOnCard;
}
bool fw_download_blocked(const char*, const char*) { return false; }

bool fw_install_start(const char*, char, bool, const char**) {
    ++w.installs;
    seam("install_start");
    return true;
}
FwInstallStatus fw_install_status(void) {
    seam("install_status");
    FwInstallStatus st{};
    st.phase = FwInstallPhase::Done;
    st.percent = 100;
    return st;
}
void fw_slots_get(FwSlotInfo out[2]) {
    out[0] = {};
    out[1] = {};
    out[0].label = 'A';
    out[0].running = true;
    out[1].label = 'B';
}
bool fw_slots_other_holds(const char*, const char*) { return false; }
void fw_library_package_name(const char* kit, const char* version, char* out, size_t n) {
    seam("package_name");
    std::snprintf(out, n, "%s-%s", kit, version);
}
/* "on_card": the refresh after a download; "is_complete": the list being made. */
bool fw_library_is_complete(const char*) {
    seam(w.downloads ? "on_card" : "is_complete");
    return false;
}
void fw_store_files_fetch(const char*, const crosspad::FwCatalog&, FwIsBeta, FwAbandoned) { seam("store_files"); }
bool fw_running_on_trial(void) { return false; }

namespace {

/* One updater per process, as on the board; each test case starts it idle with
 * no list of what the card holds. */
struct Updater {
    Updater() {
        static bool once = false;
        if (!once) fw_updater_init();
        once = true;
        w = World{};
        fw_updater_forget();
    }
};

bool download(bool install = true) {
    char why[16] = "";
    return fw_updater_download_start(kKit.c_str(), kNew.c_str(), install, 'B', why, sizeof why);
}

bool check() {
    char why[16] = "";
    return fw_updater_check_start(why, sizeof why);
}

/* A check that lists the version as missing from the card: the next download
 * takes its lease before it looks at the card. Then a clean log. */
void listAsMissing() {
    REQUIRE(check());
    const auto at = w.at;
    w = World{};
    w.at = at;
}

/* The seams of the job itself, with the state each one saw. */
std::vector<std::string> trail() {
    static const char* kSeams[] = {"verify",  "acquire",       "wait_up", "fetch",         "run",
                                   "run:end", "install_start", "release", "install_status"};
    std::vector<std::string> out;
    for (const Seen& s : w.log)
        for (const char* k : kSeams)
            if (s.seam == k) out.push_back(s.seam + " " + fw_updater_state_name(s.state));
    return out;
}

struct Press {
    int accepted = 0, refused = 0;
};

/* The user presses "Cancel" at the first `where`; what the updater does at every
 * later seam is watched. */
void pressAt(const std::string& where, Press& press) {
    w.at = [&press, where](const std::string& s) {
        if (s == where && !press.accepted && !press.refused) {
            (fw_updater_download_cancel() ? press.accepted : press.refused)++;
            return;
        }
        if (press.accepted) {
            const std::string e = error();
            CHECK((e.empty() || e == FWU_ERROR_CANCELLED));
            CHECK((fw_updater_state() != FWU_FAILED || e == FWU_ERROR_CANCELLED));   // failed only as that
            CHECK(fw_updater_state() != FWU_INSTALLING);
        }
    };
}

void requireCancelled(const Press& press) {
    CHECK(press.accepted == 1);
    CHECK(press.refused == 0);
    CHECK(fw_updater_state() == FWU_FAILED);
    CHECK(error() == "cancelled");
    CHECK(w.installs == 0);
    CHECK(w.releases == w.acquires);
    CHECK(w.releases <= 1);
    CHECK_FALSE(fw_updater_busy());
    CHECK_FALSE(fw_updater_download_cancel());
}

}  // namespace

TEST_CASE("updater: cancel at each stage of a download that fetches", "[fw][updater]") {
    Updater u;
    const std::string where = GENERATE("acquire", "verify", "wait_up", "fetch", "fetch:answered", "run", "run:end",
                                       "is_complete", "on_card");
    const bool leaseFirst = GENERATE(false, true);
    INFO("cancel at " << where << (leaseFirst ? ", package known missing" : ", card not known"));
    if (leaseFirst) listAsMissing();
    Press press;
    pressAt(where, press);
    REQUIRE(download());

    requireCancelled(press);
    if (leaseFirst) CHECK(w.releases == 1);
    // Cancelled at the card's verify: the radio is not asked for afterwards.
    if (where == "verify" && !leaseFirst) CHECK(w.acquires == 0);
    // Cancelled in mid-transfer: the download itself was told, and ended there.
    if (where == "run") CHECK(std::none_of(w.log.begin(), w.log.end(), [](const Seen& s) { return s.seam == "run:end"; }));
    const bool fetched = where == "run" || where == "run:end" || where == "on_card";
    CHECK(w.downloads == (fetched ? 1 : 0));
    CHECK(std::count_if(w.log.begin(), w.log.end(), [](const Seen& s) { return s.seam == "verify"; }) == 1);
}

TEST_CASE("updater: a cancelled download stops waiting and tells the fetch to stop", "[fw][updater]") {
    Updater u;
    Press press;
    SECTION("the link that does not come up is not waited for") {
        w.linkUp = false;
        pressAt("wait_up", press);
        REQUIRE(download());
        requireCancelled(press);
        CHECK(w.waits == 1);
    }
    SECTION("pressed before the link wait: none at all") {
        pressAt("acquire", press);
        REQUIRE(download());
        requireCancelled(press);
        CHECK(w.waits == 0);
    }
    SECTION("the catalog fetch is told") {
        pressAt("fetch", press);
        REQUIRE(download());
        requireCancelled(press);
        CHECK(w.fetchToldToStop);
    }
}

TEST_CASE("updater: cancelled is what a cancelled download says, whatever failed under it", "[fw][updater]") {
    Updater u;
    Press press;
    SECTION("the catalog did not arrive") {
        w.fetch = FwCatalogFetch::Network;
        w.at = [&](const std::string& s) {
            if (s == "fetch:answered") press.accepted += fw_updater_download_cancel();
        };
    }
    SECTION("the download failed") {
        w.download = FwDlResult::Http;
        w.at = [&](const std::string& s) {
            if (s == "run:end") press.accepted += fw_updater_download_cancel();
        };
    }
    REQUIRE(download());
    requireCancelled(press);
}

TEST_CASE("updater: cancel while the card's whole package is verified installs nothing", "[fw][updater]") {
    Updater u;
    w.wholeOnCard = true;
    Press press;
    pressAt("verify", press);
    const bool install = GENERATE(false, true);
    REQUIRE(download(install));
    requireCancelled(press);
    CHECK(w.acquires == 0);
}

TEST_CASE("updater: cancel before the job's task has run", "[fw][updater]") {
    Updater u;
    w.deferTask = true;
    w.wholeOnCard = GENERATE(false, true);
    REQUIRE(download());
    CHECK(fw_updater_state() == FWU_DOWNLOADING);
    CHECK(fw_updater_download_cancel());
    REQUIRE(w.deferred);
    w.deferred(nullptr);
    Press press;
    press.accepted = 1;
    requireCancelled(press);
    CHECK(w.downloads == 0);
}

TEST_CASE("updater: from the step to installing on, cancel is refused and the install goes on", "[fw][updater]") {
    Updater u;
    const std::string where = GENERATE("release", "package_name", "spawn_install", "install_start", "install_status");
    const bool wholeOnCard = GENERATE(false, true);
    if (wholeOnCard && where == "release") return;   // no lease, no release
    INFO("press at " << where);
    w.wholeOnCard = wholeOnCard;
    int presses = 0, accepted = 0;
    // A fetched package: the radio's release is the first seam after the step.
    bool past = wholeOnCard;
    w.at = [&](const std::string& s) {
        if (s == "release") past = true;
        if (s == where && past) {
            ++presses;
            accepted += fw_updater_download_cancel();
        }
    };
    REQUIRE(download());
    CHECK(presses > 0);
    CHECK(accepted == 0);
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
    CHECK(error().empty());
    CHECK(w.installs == 1);
}

TEST_CASE("updater: the state is never installing while cancel would be accepted", "[fw][updater]") {
    Updater u;
    w.wholeOnCard = GENERATE(false, true);
    int installing = 0;
    w.at = [&](const std::string&) {
        if (fw_updater_state() != FWU_INSTALLING) return;
        ++installing;
        CHECK_FALSE(fw_updater_download_cancel());
    };
    REQUIRE(download());
    CHECK(installing >= 3);   // the install task's start, the start, the status
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
}

TEST_CASE("updater: cancel with no job is false and changes nothing", "[fw][updater]") {
    Updater u;
    CHECK_FALSE(fw_updater_download_cancel());
    CHECK(fw_updater_state() == FWU_IDLE);
    CHECK(error().empty());

    REQUIRE(download());
    REQUIRE(fw_updater_state() == FWU_READY_TO_RESTART);
    CHECK_FALSE(fw_updater_download_cancel());
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
    CHECK(error().empty());
}

TEST_CASE("updater: cancel after a download that could not get its task is false", "[fw][updater]") {
    Updater u;
    w.taskFails = true;
    CHECK_FALSE(download());
    CHECK_FALSE(fw_updater_download_cancel());
    CHECK_FALSE(fw_updater_busy());
}

TEST_CASE("updater: cancel during the user's check is false and changes nothing", "[fw][updater]") {
    Updater u;
    int presses = 0, accepted = 0;
    w.at = [&](const std::string&) {
        ++presses;
        accepted += fw_updater_download_cancel();
    };
    REQUIRE(check());
    CHECK(presses > 0);
    CHECK(accepted == 0);
    CHECK(fw_updater_state() == FWU_AVAILABLE);
    CHECK(error().empty());
    CHECK(w.releases == 1);
}

TEST_CASE("updater: cancel during a background check is false and changes nothing", "[fw][updater]") {
    Updater u;
    w.idle = true;
    int presses = 0, accepted = 0;
    w.at = [&](const std::string&) {
        ++presses;
        accepted += fw_updater_download_cancel();
        CHECK(fw_updater_state() != FWU_CHECKING);   // a background check shows only its result
        CHECK(fw_updater_state() != FWU_FAILED);
    };
    fw_updater_set_boot_check(true);
    fw_updater_launcher_ready();
    CHECK(presses > 0);
    CHECK(accepted == 0);
    w.at = [](const std::string&) {};
    char latest[FWU_VERSION_LEN];
    fw_updater_latest(latest, sizeof latest);
    CHECK(std::string(latest) == kNew);   // it ran to its end
    CHECK(w.releases == 1);
    CHECK(error().empty());
}

/* The boot's check is started once in a process: a test case for each stage. */
TEST_CASE("updater: a pad press still abandons a background check that waits for the link", "[fw][updater]") {
    Updater u;
    w.idle = true;
    w.linkUp = false;
    w.at = [&](const std::string& s) {
        if (s == "wait_up") s_bus.postPadPressed(0, true, 100);
    };
    fw_updater_launcher_ready();
    CHECK(w.waits == 1);
    CHECK(w.releases == 1);
    CHECK(fw_updater_state() == FWU_IDLE);
}

TEST_CASE("updater: a pad press still abandons a background check that fetches", "[fw][updater]") {
    Updater u;
    w.idle = true;
    w.at = [&](const std::string& s) {
        if (s == "fetch") s_bus.postPadPressed(0, true, 100);
    };
    fw_updater_launcher_ready();
    CHECK(w.fetchToldToStop);
    CHECK(w.releases == 1);
    CHECK(fw_updater_state() == FWU_IDLE);
}

/* Under a kit's pad logic a press posts no event: the idle job finds it. */
TEST_CASE("updater: a press the bus does not carry abandons a background check too", "[fw][updater]") {
    Updater u;
    w.idle = true;
    w.at = [&](const std::string& s) {
        if (s != "fetch") return;
        REQUIRE(s_idleFn);
        s_pads.handlePadPress(3, 100);
        s_idleFn(nullptr);
    };
    fw_updater_launcher_ready();
    CHECK(w.fetchToldToStop);
    CHECK(w.releases == 1);
}

TEST_CASE("updater: the download after a cancelled one works", "[fw][updater]") {
    Updater u;
    const std::string where = GENERATE("verify", "run");
    Press press;
    pressAt(where, press);
    REQUIRE(download());
    requireCancelled(press);

    w = World{};
    REQUIRE(download());
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
    CHECK(error().empty());
    CHECK(w.downloads == 1);
    CHECK(w.installs == 1);
}

TEST_CASE("updater: without a cancel the states of a download and install", "[fw][updater]") {
    Updater u;
    REQUIRE(download());
    CHECK(trail() == std::vector<std::string>{
                         "verify downloading", "acquire downloading", "wait_up downloading", "fetch downloading",
                         "run downloading", "run:end downloading", "release downloading", "install_start installing",
                         "install_status installing"});
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
    CHECK(error().empty());
}

TEST_CASE("updater: without a cancel the states of an install from the card, and of a download alone",
          "[fw][updater]") {
    Updater u;
    w.wholeOnCard = true;
    REQUIRE(download());
    CHECK(trail() == std::vector<std::string>{"verify downloading", "install_start installing",
                                              "install_status installing"});
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);

    w = World{};
    REQUIRE(download(false));
    CHECK(trail() == std::vector<std::string>{"verify downloading", "acquire downloading", "wait_up downloading",
                                              "fetch downloading", "run downloading", "run:end downloading",
                                              "release downloading"});
    CHECK(fw_updater_state() == FWU_IDLE);   // not what a check called the latest
    CHECK(w.installs == 0);
}

TEST_CASE("updater: without a cancel a failed download says why", "[fw][updater]") {
    Updater u;
    w.download = FwDlResult::Network;
    REQUIRE(download());
    CHECK(fw_updater_state() == FWU_FAILED);
    CHECK(error() == "network");
    CHECK(w.installs == 0);
    CHECK(w.releases == 1);
}

TEST_CASE("updater: the bytes of the running download, both of the same one", "[fw][updater]") {
    Updater u;
    std::vector<std::pair<std::string, Bytes>> seen;
    const auto record = [&](const std::string& s) { seen.push_back({s, bytes()}); };
    const auto at = [&](const std::string& s) {
        for (const auto& p : seen)
            if (p.first == s) return p.second;
        FAIL("no seam " << s);
        return Bytes{};
    };
    for (int job = 0; job < 2; ++job) {
        INFO("job " << job);
        seen.clear();
        w = World{};
        w.at = record;
        REQUIRE(download(false));
        // Nothing of the download before: the size is unknown until the catalog has said.
        CHECK(at("verify") == Bytes{0, 0});
        CHECK(at("fetch") == Bytes{0, 0});
        CHECK(at("run") == Bytes{kHalf, kSum});
        CHECK(at("run:end") == Bytes{kSum, kSum});
        CHECK(bytes() == Bytes{kSum, kSum});   // and of the last one afterwards
    }
}

TEST_CASE("updater: a request that gets no answer is made again before the check has failed", "[fw][updater]") {
    Updater u;
    w.at = [](const std::string& s) {
        if (s == "fetch") CHECK(fw_updater_state() == FWU_CHECKING);
    };
    SECTION("the second try answers") {
        w.noAnswers = 1;
        REQUIRE(check());
        CHECK(w.fetches == 2);
        CHECK(fw_updater_state() == FWU_AVAILABLE);
        CHECK(error().empty());
    }
    SECTION("none does") {
        w.noAnswers = 9;
        REQUIRE(check());
        CHECK(w.fetches == 3);
        CHECK(fw_updater_state() == FWU_FAILED);
        CHECK(error() == "catalog:network");
    }
    SECTION("a server that answers with an error is not asked again") {
        w.fetch = FwCatalogFetch::Http;
        REQUIRE(check());
        CHECK(w.fetches == 1);
        CHECK(fw_updater_state() == FWU_FAILED);
    }
}

TEST_CASE("updater: a cancelled download does not ask again", "[fw][updater]") {
    Updater u;
    w.noAnswers = 1;
    Press press;
    pressAt("fetch", press);
    REQUIRE(download());
    requireCancelled(press);
    CHECK(w.fetches == 1);
}

TEST_CASE("updater: checks held for a restart end quietly", "[fw][updater]") {
    Updater u;
    const std::string where = GENERATE("acquire", "wait_up", "fetch", "fetch:answered", "store_files");
    INFO("held at " << where);
    w.at = [&](const std::string& s) {
        if (s == where) fw_updater_hold_checks(true);
    };
    REQUIRE(check());
    CHECK(fw_updater_state() == FWU_IDLE);
    CHECK(error().empty());
    CHECK_FALSE(fw_updater_busy());
    CHECK(w.releases == w.acquires);
    CHECK(w.fetches <= 1);

    w.at = [](const std::string&) {};
    CHECK_FALSE(check());   // and none starts
    CHECK_FALSE(fw_updater_busy());
    fw_updater_hold_checks(false);
    CHECK(check());
    CHECK(fw_updater_state() == FWU_AVAILABLE);
}

TEST_CASE("updater: a background check that is held leaves what is shown", "[fw][updater]") {
    Updater u;
    REQUIRE(check());
    REQUIRE(fw_updater_state() == FWU_AVAILABLE);
    w.at = [](const std::string& s) {
        if (s == "fetch") fw_updater_hold_checks(true);
    };
    w.idle = true;
    const int fetches = w.fetches;
    fw_updater_set_boot_check(true);
    fw_updater_launcher_ready();
    CHECK(w.fetches == fetches + 1);
    CHECK(fw_updater_state() == FWU_AVAILABLE);
    fw_updater_hold_checks(false);
}

TEST_CASE("updater: a hold does not touch a download", "[fw][updater]") {
    Updater u;
    w.at = [](const std::string& s) {
        if (s == "fetch") fw_updater_hold_checks(true);
    };
    REQUIRE(download());
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
    fw_updater_hold_checks(false);
}

TEST_CASE("updater: a download asks for no catalog when there is one of a moment ago", "[fw][updater]") {
    Updater u;
    w.recent = true;
    SECTION("it is enough") {
        REQUIRE(download());
        CHECK(w.fetches == 0);
        CHECK(w.downloads == 1);
    }
    SECTION("it does not name the version") {
        w.recentHas = "1.0.0";
        REQUIRE(download());
        CHECK(w.fetches == 1);
        CHECK(w.downloads == 1);
    }
    SECTION("its files are gone from the server") {
        w.recentDownload = GENERATE(FwDlResult::Http, FwDlResult::Mismatch);
        w.at = [](const std::string& seam) {
            if (seam == "fetch") CHECK(fw_updater_state() == FWU_DOWNLOADING);   // no failure in between
        };
        REQUIRE(download());
        CHECK(w.fetches == 1);
        CHECK(w.downloads == 2);
    }
    CHECK(fw_updater_state() == FWU_READY_TO_RESTART);
    CHECK(error().empty());
    CHECK(w.installs == 1);
    CHECK(w.releases == w.acquires);
}

TEST_CASE("updater: another catalog is no help for a full card", "[fw][updater]") {
    Updater u;
    w.recent = true;
    w.recentDownload = FwDlResult::CardFull;
    REQUIRE(download());
    CHECK(w.fetches == 0);
    CHECK(fw_updater_state() == FWU_FAILED);
    CHECK(error() == "card_full");
}
