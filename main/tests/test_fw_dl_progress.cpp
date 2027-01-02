// What a download shows before its own first byte (main/include/fw_dl_progress.h).
#include <atomic>
#include <thread>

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

TEST_CASE("bytes: done and total of the download, as a pair") {
    Counters p;
    FwDlBytes b = fw_dl_progress_bytes(p);
    CHECK(b.done == 0);
    CHECK(b.total == 0);

    fw_dl_progress_begin(p, kFirstPackage);
    p.done.store(kChunk);
    b = fw_dl_progress_bytes(p);
    CHECK(b.done == kChunk);
    CHECK(b.total == kFirstPackage);

    p.done.store(kFirstPackage);
    b = fw_dl_progress_bytes(p);
    CHECK(b.done == kFirstPackage);
    CHECK(b.total == kFirstPackage);
}

TEST_CASE("bytes: done is never above total") {
    Counters p;
    p.total.store(kFirstPackage);
    p.done.store(kFirstPackage + kChunk);
    FwDlBytes b = fw_dl_progress_bytes(p);
    CHECK(b.done == kFirstPackage);
    CHECK(b.total == kFirstPackage);
    CHECK(fw_dl_progress_percent(p) == 100);

    p.total.store(0);   // the size is not known
    b = fw_dl_progress_bytes(p);
    CHECK(b.done == 0);
    CHECK(b.total == 0);
    CHECK(fw_dl_progress_percent(p) == 0);
}

/* Download i has the total kBase + i * kStep and counts 0 or `total - kShort`:
 * no other download's count, clamped or not, is one of those two. */
TEST_CASE("bytes: a pair read while the next downloads begin belongs to one download") {
    constexpr uint32_t kBase = 1000000, kStep = 10, kShort = 3, kDownloads = 300000;
    Counters p;
    std::atomic<bool> over{false};
    std::thread job([&] {
        for (uint32_t i = 0; i < kDownloads; ++i) {
            const uint32_t total = kBase + i * kStep;
            fw_dl_progress_begin(p, total);
            p.done.store(total - kShort);
        }
        over.store(true);
    });
    uint64_t reads = 0, impossible = 0;
    FwDlBytes worst{};
    while (!over.load()) {
        const FwDlBytes b = fw_dl_progress_bytes(p);
        ++reads;
        const bool nothingYet = b.total == 0 && b.done == 0;
        const bool oneDownload = b.total >= kBase && (b.total - kBase) % kStep == 0 &&
                                 (b.done == 0 || b.done == b.total - kShort);
        if (!nothingYet && !oneDownload) {
            ++impossible;
            worst = b;
        }
    }
    job.join();
    INFO("reads " << reads << ", last impossible pair " << worst.done << "/" << worst.total);
    CHECK(reads > 0);
    CHECK(impossible == 0);
}
