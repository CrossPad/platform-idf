// SPDX-License-Identifier: GPL-3.0-or-later
// main/msc_card_io.cpp over a card in memory. The helpers below are TinyUSB's
// side: a command goes in pieces of the buffer's size, a write's piece is
// received in the buffer set before it, a read's is sent from the one set
// during its call. Built once per chip: the run's length and count differ.
#include <catch2/catch_test_macros.hpp>

#include "msc_card_io.h"
#include "esp_heap_caps.h"
#include "sdmmc_cmd.h"
#include "soc/soc_caps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kSec = 512;
constexpr uint32_t kCapacity = 4096;
constexpr uint32_t kRun = SOC_SDMMC_PSRAM_DMA_CAPABLE ? 64 : 32;

struct Access { bool write; uint32_t lba, sectors; };

std::atomic<uint32_t> g_keepFrom{UINT32_MAX};   // the card keeps transfers from this sector on until the process ends

// Destroyed after everything declared below it: the card lets go then, and its
// thread has the time to finish while the process ends.
struct ProcessEnd {
    ~ProcessEnd() {
        if (g_keepFrom.exchange(UINT32_MAX) != UINT32_MAX) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
} g_processEnd;

std::mutex            g_m;
// Never destroyed: the card's thread runs until the process is gone.
std::vector<uint8_t>& g_card = *new std::vector<uint8_t>(kCapacity * kSec);
std::vector<Access>&  g_log = *new std::vector<Access>;
uint32_t              g_badSector = UINT32_MAX;
int                   g_delayMs = 0;
std::atomic<bool>     g_hang{false};       // the card keeps the transfer it was given
int                   g_allocsLeft = -1;   // -1: no limit
sdmmc_card_t          g_desc = {{(int)kCapacity, (int)kSec}};

// The driver's own buffer, four sectors, and the one it was given instead.
uint8_t  g_ownBuf[4 * kSec];
uint8_t *g_buf = g_ownBuf;
uint32_t g_bufSize = sizeof(g_ownBuf);

void setBuffer(void *buffer, uint16_t size) {
    g_buf = buffer ? static_cast<uint8_t *>(buffer) : g_ownBuf;
    g_bufSize = buffer ? size : sizeof(g_ownBuf);
}

esp_err_t access(bool write, uint32_t lba, uint32_t n) {
    if (g_delayMs) std::this_thread::sleep_for(std::chrono::milliseconds(g_delayMs));
    g_log.push_back({write, lba, n});
    if (lba + n > kCapacity) return ESP_FAIL;
    return g_badSector >= lba && g_badSector < lba + n ? ESP_FAIL : ESP_OK;
}

void fresh() {
    std::lock_guard<std::mutex> l(g_m);
    for (size_t i = 0; i < g_card.size(); ++i) g_card[i] = (uint8_t)(i / kSec * 7 + i);
    g_log.clear();
    g_badSector = UINT32_MAX;
    g_delayMs = 0;
}

void started() {
    static const esp_err_t r = msc_card_io_start(&g_desc, setBuffer);
    REQUIRE(r == ESP_OK);
    fresh();
}

std::vector<uint8_t> pattern(uint32_t sectors, uint8_t seed) {
    std::vector<uint8_t> v(sectors * kSec);
    for (size_t i = 0; i < v.size(); ++i) v[i] = (uint8_t)(i * 31 + i / 509 + seed);
    return v;
}

esp_err_t write10(uint32_t lba, const std::vector<uint8_t>& d, uint32_t stopAfter = UINT32_MAX) {
    const uint32_t total = (uint32_t)d.size();
    for (uint32_t done = 0; done < total && done < stopAfter;) {
        const uint32_t n = std::min(g_bufSize, total - done);
        std::memcpy(g_buf, d.data() + done, n);
        const esp_err_t e = msc_card_io_write(lba + done / kSec, g_buf, n / kSec, done, total);
        if (e != ESP_OK) return e;
        done += n;
    }
    return ESP_OK;
}

esp_err_t read10(uint32_t lba, uint32_t sectors, std::vector<uint8_t>& out, uint32_t stopAfter = UINT32_MAX) {
    const uint32_t total = sectors * kSec;
    out.assign(total, 0);
    for (uint32_t done = 0; done < total && done < stopAfter;) {
        const uint32_t n = std::min(g_bufSize, total - done);
        const esp_err_t e = msc_card_io_read(lba + done / kSec, g_buf, n / kSec, done, total);
        if (e != ESP_OK) return e;
        if (g_delayMs) std::this_thread::sleep_for(std::chrono::milliseconds(g_delayMs));   // on the wire
        std::memcpy(out.data() + done, g_buf, n);
        done += n;
    }
    return ESP_OK;
}

void hang(size_t lba) {
    while (g_hang || lba >= g_keepFrom) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// The host's side of a late card: the command again, until it is taken.
template <class Command>
bool retried(Command command) {
    for (int i = 0; i < 5000; ++i) {
        if (command() == ESP_OK) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

std::vector<Access> accesses() {
    std::lock_guard<std::mutex> l(g_m);
    return g_log;
}

bool onCard(uint32_t lba, const std::vector<uint8_t>& d) {
    std::lock_guard<std::mutex> l(g_m);
    return std::memcmp(g_card.data() + lba * kSec, d.data(), d.size()) == 0;
}

} // namespace

void *heap_caps_malloc(size_t size, uint32_t) {
    if (g_allocsLeft == 0) return nullptr;
    if (g_allocsLeft > 0) --g_allocsLeft;
    return std::malloc(size);
}
void heap_caps_free(void *p) { std::free(p); }

esp_err_t sdmmc_write_sectors(sdmmc_card_t *, const void *src, size_t start, size_t count) {
    hang(start);
    std::lock_guard<std::mutex> l(g_m);
    const esp_err_t e = access(true, (uint32_t)start, (uint32_t)count);
    if (e == ESP_OK) std::memcpy(g_card.data() + start * kSec, src, count * kSec);
    return e;
}

esp_err_t sdmmc_read_sectors(sdmmc_card_t *, void *dst, size_t start, size_t count) {
    hang(start);
    std::lock_guard<std::mutex> l(g_m);
    const esp_err_t e = access(false, (uint32_t)start, (uint32_t)count);
    if (e == ESP_OK) std::memcpy(dst, g_card.data() + start * kSec, count * kSec);
    return e;
}

// First in the file: the one start that must fail comes before the one that lasts.
TEST_CASE("without memory every piece is a transfer of its own, in the driver's buffer") {
    fresh();
    g_allocsLeft = 1;
    REQUIRE(msc_card_io_start(&g_desc, setBuffer) == ESP_ERR_NO_MEM);
    g_allocsLeft = -1;
    REQUIRE(g_buf == g_ownBuf);
    const auto d = pattern(16, 1);
    REQUIRE(write10(100, d) == ESP_OK);
    REQUIRE(onCard(100, d));
    REQUIRE(accesses().size() == 4);
    std::vector<uint8_t> r;
    REQUIRE(read10(100, 16, r) == ESP_OK);
    REQUIRE(r == d);
}

TEST_CASE("a write reaches the card in whole runs, before its last piece returns") {
    started();
    g_delayMs = 2;
    const auto d = pattern(128, 2);
    REQUIRE(write10(64, d) == ESP_OK);
    REQUIRE(onCard(64, d));
    const auto log = accesses();
    REQUIRE(log.size() == 128 / kRun);
    for (uint32_t i = 0; i < log.size(); ++i) {
        CHECK(log[i].write);
        CHECK(log[i].lba == 64 + i * kRun);
        CHECK(log[i].sectors == kRun);
    }
}

TEST_CASE("any length arrives whole, and touches nothing beside it") {
    started();
    for (uint32_t n : {1u, 8u, 31u, 32u, 33u, 64u, 100u, 129u, 255u}) {
        fresh();
        const std::vector<uint8_t> before(g_card);
        const auto d = pattern(n, (uint8_t)n);
        REQUIRE(write10(500, d) == ESP_OK);
        auto want = before;
        std::copy(d.begin(), d.end(), want.begin() + 500 * kSec);
        REQUIRE(g_card == want);
        std::vector<uint8_t> r;
        REQUIRE(read10(499, n + 2, r) == ESP_OK);
        REQUIRE(std::equal(r.begin(), r.end(), want.begin() + 499 * kSec));
    }
}

TEST_CASE("a write the card refuses is refused to the host, wherever in the command it was") {
    started();
    for (uint32_t bad : {0u, 40u, 127u}) {
        fresh();
        g_badSector = 200 + bad;
        REQUIRE(write10(200, pattern(128, 3)) == ESP_FAIL);
        g_badSector = UINT32_MAX;
        const auto d = pattern(40, 4);
        REQUIRE(write10(200, d) == ESP_OK);   // and the next command starts clean
        REQUIRE(onCard(200, d));
    }
}

TEST_CASE("a read error is reported where it is, not before") {
    started();
    g_badSector = 300 + 140;
    std::vector<uint8_t> r;
    REQUIRE(read10(300, 128, r) == ESP_OK);      // the bad sector was read ahead, and is nobody's yet
    REQUIRE(read10(428, 128, r) == ESP_FAIL);
    g_badSector = UINT32_MAX;
    REQUIRE(read10(428, 128, r) == ESP_OK);
}

TEST_CASE("long reads in a row are read ahead once, short ones not at all") {
    started();
    std::vector<uint8_t> all, r;
    for (uint32_t at = 0; at < 1024; at += 128) {
        REQUIRE(read10(at, 128, r) == ESP_OK);
        all.insert(all.end(), r.begin(), r.end());
    }
    REQUIRE(std::equal(all.begin(), all.end(), g_card.begin()));
    REQUIRE(read10(3000, 8, r) == ESP_OK);       // waits for what was still in flight
    auto log = accesses();
    for (size_t i = 0; i + 1 < log.size(); ++i) CHECK(log[i].lba == i * kRun);
    CHECK(log.back().lba == 3000);
    REQUIRE(read10(3008, 8, r) == ESP_OK);
    CHECK(accesses().size() == log.size() + 1);
}

TEST_CASE("a short read inside what was read ahead gets its own sectors") {
    started();
    std::vector<uint8_t> r;
    REQUIRE(read10(0, 128, r) == ESP_OK);
    for (uint32_t at : {128u, 136u, 144u, 160u}) {
        REQUIRE(read10(at, 8, r) == ESP_OK);
        CHECK(std::equal(r.begin(), r.end(), g_card.begin() + at * kSec));
    }
}

TEST_CASE("reading ahead stops at the end of the card") {
    started();
    std::vector<uint8_t> r;
    REQUIRE(read10(kCapacity - 128 - 40, 128, r) == ESP_OK);
    REQUIRE(read10(kCapacity - 40, 40, r) == ESP_OK);
    REQUIRE(std::equal(r.begin(), r.end(), g_card.end() - 40 * kSec));
    for (const Access& a : accesses()) CHECK(a.lba + a.sectors <= kCapacity);
}

TEST_CASE("a write drops what was read ahead before it") {
    started();
    g_delayMs = 1;
    std::vector<uint8_t> r;
    for (uint8_t i = 0; i < 10; ++i) {
        REQUIRE(read10(2000, 128, r) == ESP_OK);     // 2128 on is being read ahead
        const auto d = pattern(130, i);
        REQUIRE(write10(2128, d) == ESP_OK);
        REQUIRE(read10(2128, 130, r) == ESP_OK);
        REQUIRE(r == d);
    }
}

TEST_CASE("a command cut off by a reset leaves nothing for the next one") {
    started();
    const auto cut = pattern(128, 5);
    REQUIRE(write10(1000, cut, 64 * kSec) == ESP_OK);     // 64 of 128 sectors arrived
    std::vector<uint8_t> r;
    REQUIRE(read10(1000, 64, r) == ESP_OK);
    REQUIRE(std::equal(r.begin(), r.end(), cut.begin()));

    REQUIRE(read10(2000, 128, r, 64 * kSec) == ESP_OK);   // a read left half way
    const auto d = pattern(128, 6);
    REQUIRE(write10(1500, d) == ESP_OK);
    REQUIRE(onCard(1500, d));
    REQUIRE(read10(2000, 128, r) == ESP_OK);
    REQUIRE(std::equal(r.begin(), r.end(), g_card.begin() + 2000 * kSec));
}

TEST_CASE("what a late card had queued never lands on a newer write") {
    started();
    const auto old = pattern(128, 7), newer = pattern(40, 8);
    const std::vector<uint8_t> before(g_card);
    g_hang = true;
    REQUIRE(write10(600, old) == ESP_ERR_TIMEOUT);
    REQUIRE(g_buf == g_ownBuf);
    std::vector<uint8_t> r;
    CHECK(write10(600, newer) == ESP_ERR_TIMEOUT);       // refused, not sent past the late one
    CHECK(read10(600, 8, r) == ESP_ERR_TIMEOUT);
    g_hang = false;
    REQUIRE(retried([&] { return write10(600, newer); }));
    REQUIRE(onCard(600, newer));

    const auto log = accesses();
    CHECK(log[0].lba == 600);
    CHECK(log[0].sectors == kRun);                       // the one the card had
    uint32_t sectors = 0;
    for (size_t i = 1; i < log.size(); ++i) sectors += log[i].sectors;
    CHECK(sectors == 40);                                // and none of those behind it
    CHECK(std::equal(before.begin() + 664 * kSec, before.begin() + 728 * kSec, g_card.begin() + 664 * kSec));

    fresh();                                             // every buffer is back
    REQUIRE(write10(64, old) == ESP_OK);
    REQUIRE(onCard(64, old));
    CHECK(accesses().size() == 128 / kRun);
}

TEST_CASE("reads go on after a late card") {
    started();
    std::vector<uint8_t> r;
    g_hang = true;
    REQUIRE(read10(3200, 128, r) == ESP_ERR_TIMEOUT);
    g_hang = false;
    REQUIRE(retried([&] { return read10(1200, 128, r); }));
    REQUIRE(std::equal(r.begin(), r.end(), g_card.begin() + 1200 * kSec));
    REQUIRE(read10(3200, 128, r) == ESP_OK);
    REQUIRE(std::equal(r.begin(), r.end(), g_card.begin() + 3200 * kSec));
}

// Under ctest every case is a process of its own: this one is judged by how it ends.
TEST_CASE("a run the card still has when the process ends finds the card there") {
    started();
    g_keepFrom = 128;
    std::vector<uint8_t> r;
    REQUIRE(read10(0, 128, r) == ESP_OK);        // the card has the run read ahead behind it
}
