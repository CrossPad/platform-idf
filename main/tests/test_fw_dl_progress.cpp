// What a download shows before its own first byte (main/include/fw_dl_progress.h).
#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "fw_dl_progress.h"

namespace {

/* Counters, field for field. */
struct Counters {
    std::atomic<uint32_t> done{0};
    std::atomic<uint32_t> total{0};
};

constexpr uint32_t kChunk = 4096;
constexpr uint32_t kFirstPackage = 3 * 1024 * 1024;
constexpr uint32_t kSecondPackage = 5 * 1024 * 1024;

/* One counter pair for the whole boot, as the updater keeps it: the first
 * download of the session has run to its end. */
void finish_a_download(Counters& p) {
    fw_dl_progress_begin(p, kFirstPackage);
    p.done.store(kFirstPackage);
}

}  // namespace

TEST_CASE("a fresh boot's download starts at 0") {
    Counters p;
    REQUIRE(fw_dl_progress_percent(p) == 0);
    fw_dl_progress_begin(p);
    REQUIRE(fw_dl_progress_percent(p) == 0);
}

TEST_CASE("the next job starts at 0, not at the last download's 100") {
    Counters p;
    finish_a_download(p);
    REQUIRE(fw_dl_progress_percent(p) == 100);

    // The job is published as downloading here; the size is not known yet.
    fw_dl_progress_begin(p);
    REQUIRE(fw_dl_progress_percent(p) == 0);

    // The catalog has answered, no byte has arrived.
    fw_dl_progress_begin(p, kSecondPackage);
    REQUIRE(fw_dl_progress_percent(p) == 0);

    p.done.store(kChunk);
    REQUIRE(fw_dl_progress_percent(p) == 0);
    p.done.store(kSecondPackage / 2);
    REQUIRE(fw_dl_progress_percent(p) == 50);
    p.done.store(kSecondPackage);
    REQUIRE(fw_dl_progress_percent(p) == 100);
}

TEST_CASE("a download that failed part way leaves nothing for the next one") {
    Counters p;
    fw_dl_progress_begin(p, kFirstPackage);
    p.done.store(kFirstPackage / 4);
    REQUIRE(fw_dl_progress_percent(p) == 25);

    fw_dl_progress_begin(p);
    REQUIRE(fw_dl_progress_percent(p) == 0);
}

TEST_CASE("a package of the largest size a counter holds still ends at 100") {
    Counters p;
    fw_dl_progress_begin(p, UINT32_MAX);
    p.done.store(UINT32_MAX);
    REQUIRE(fw_dl_progress_percent(p) == 100);
    p.done.store(UINT32_MAX / 2);
    REQUIRE(fw_dl_progress_percent(p) == 49);
}
