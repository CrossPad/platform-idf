// SPDX-License-Identifier: GPL-3.0-or-later
// FS_PUT (main/file_transfer.cpp) against a card that refuses a write, and
// ASSETS_BEGIN streams that end badly over a partition in memory. The
// whole file is built for the host over fakes_fx/; the "card" is a temporary
// folder, and RLIMIT_FSIZE makes the kernel refuse writes past a size,
// which is what a full card does to fwrite() and fclose().
#include <catch2/catch_test_macros.hpp>

#include "file_transfer.h"

#include "CrosspadPlatform.hpp"
#include "esp_crc.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "tusb_cdc_acm.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

const size_t kChunk = 4096;              // FX_CHUNK, the host's chunk as well
const int64_t kQuietUs = 250 * 1000;     // FX_FAIL_QUIET_US

std::string cardPath(const char *name) { return std::string(FX_ROOT_SDCARD) + "/" + name; }

bool exists(const std::string &path) { return access(path.c_str(), F_OK) == 0; }

/** The card is full once a file reaches `bytes`; the limit goes with the scope. */
struct FullCardAt {
    rlimit before{};
    explicit FullCardAt(rlim_t bytes) {
        std::signal(SIGXFSZ, SIG_IGN);
        getrlimit(RLIMIT_FSIZE, &before);
        rlimit lim = before;
        lim.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &lim);
    }
    ~FullCardAt() { setrlimit(RLIMIT_FSIZE, &before); }
};

/** What the board sends until `want` shows up (the worker is another thread). */
std::string replyWith(const char *want) {
    std::string got;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        got += fake_fx_take_tx();
        if (got.find(want) != std::string::npos) return got;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return got + "<timeout>";   // never the wanted text: callers search for it
}

/** What the board sends when nothing more is expected of it. */
std::string replyAfterPause() {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return fake_fx_take_tx();
}

/** One received buffer, routed the way the drain loop in app_main routes it,
 *  @p lateUs after it reached the board.
 *  @return true when it was read as a command line. */
bool hostSends(const std::string &bytes, int64_t lateUs = 0) {
    static int64_t lastUs = 0;
    const int64_t arrivedUs = esp_timer_get_time();
    const int64_t quietUs = arrivedUs - lastUs;
    lastUs = arrivedUs;
    fake_fx_advance_us(lateUs);
    const auto *data = reinterpret_cast<const uint8_t *>(bytes.data());
    fx_stream_settle(arrivedUs, quietUs, data, bytes.size());
    if (fx_stream_active()) {
        fx_process_data(data, bytes.size());
        return false;
    }
    return fx_handle_cdc(bytes.data(), bytes.size());
}

std::string payload(size_t n) {
    std::string p(n, '\0');
    for (size_t i = 0; i < n; i++) p[i] = static_cast<char>('a' + i % 23);
    return p;
}

std::string putLine(const std::string &data, const std::string &path) {
    char head[64];
    std::snprintf(head, sizeof(head), "FS_PUT %u %08x ", static_cast<unsigned>(data.size()),
                  static_cast<unsigned>(esp_crc32_le(0, reinterpret_cast<const uint8_t *>(data.data()),
                                                     static_cast<uint32_t>(data.size()))));
    return head + path;
}

size_t count(const std::string &text, const char *what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) n++;
    return n;
}

/** ctest runs the cases as processes side by side: each has a card of its own. */
struct OwnFolder {
    char dir[32] = "/tmp/fx_card_XXXXXX";
    OwnFolder() { if (!mkdtemp(dir) || chdir(dir) != 0) std::abort(); }
    ~OwnFolder() { std::error_code e; std::filesystem::remove_all(dir, e); }
} s_ownFolder;

/** How file_transfer.cpp's rename() answers; touched only while the worker is idle. */
struct Renames {
    bool replaces = false;                      // LittleFS; FatFs refuses a name that is taken
    int done = 0;
    std::function<bool(int nth)> refuse;        // true: the card fails this one
    std::function<void()> around;               // before and after each: what a cut there leaves
} s_renames;

void freshCard() {
    mkdir(FX_ROOT_SDCARD, 0755);
    for (const char *name : {"a.wav", "a.wav.part", "a.wav.bak", "b.wav", "b.wav.part"}) unlink(cardPath(name).c_str());
    s_renames = {};
    fake_fx_take_tx();
}

void onCard(const char *name, const std::string &data) { std::ofstream(cardPath(name), std::ios::binary) << data; }

/** What a file on the card holds; "<none>" when it is not there. */
std::string read(const char *name) {
    std::ifstream f(cardPath(name), std::ios::binary);
    if (!f) return "<none>";
    return {std::istreambuf_iterator<char>(f), {}};
}

/** One upload of a chunk or less. @return the board's last line. */
std::string put(const char *name, const std::string &data) {
    REQUIRE(hostSends(putLine(data, cardPath(name))));
    REQUIRE(replyWith("FS_READY") == "FS_READY\r\n");
    hostSends(data);
    std::string seen = replyWith("FS_");
    seen += replyAfterPause();
    return seen.substr(seen.find("FS_"));
}

} // namespace

extern "C" int fake_fx_rename(const char *from, const char *to) noexcept {
    const int nth = ++s_renames.done;
    if (s_renames.around) s_renames.around();
    int rc = -1;
    if (s_renames.refuse && s_renames.refuse(nth)) errno = EIO;
    else if (!s_renames.replaces && exists(to)) errno = EEXIST;
    else rc = std::rename(from, to);
    const int e = errno;
    if (s_renames.around) s_renames.around();
    errno = e;
    return rc;
}

TEST_CASE("FS_PUT stores a file and answers per chunk", "[file_transfer]") {
    freshCard();
    const std::string data = payload(6000);
    REQUIRE(hostSends(putLine(data, cardPath("a.wav"))));
    CHECK(replyWith("FS_READY") == "FS_READY\r\n");

    hostSends(data.substr(0, kChunk));
    CHECK(replyWith("OK ") == "OK 4096/6000\r\n");
    hostSends(data.substr(kChunk));
    const std::string end = replyWith("FS_OK");
    CHECK(end.find("OK 6000/6000\r\n") == 0);
    CHECK(end.find("FS_OK ") != std::string::npos);

    CHECK_FALSE(fx_stream_active());
    struct stat st{};
    REQUIRE(stat(cardPath("a.wav").c_str(), &st) == 0);
    CHECK(st.st_size == 6000);
    CHECK_FALSE(exists(cardPath("a.wav.part")));
}

TEST_CASE("a refused write in the middle of FS_PUT gives the pipe back to commands", "[file_transfer]") {
    freshCard();
    const int errorsBefore = crosspad::getPadAnimator().errors;
    const std::string data = payload(5 * kChunk);
    REQUIRE(hostSends(putLine(data, cardPath("a.wav"))));
    REQUIRE(replyWith("FS_READY") == "FS_READY\r\n");

    std::string seen;
    {
        FullCardAt full(6000);
        // stdio may hold part of a chunk back, so the refusal can come one
        // chunk after the one that crossed the limit; one chunk stays unsent.
        for (size_t sent = 0; sent < 4 * kChunk && count(seen, "FS_ERR") == 0; sent += kChunk) {
            hostSends(data.substr(sent, kChunk));
            seen += replyWith("\r\n");
        }
    }
    CHECK(count(seen, "FS_ERR write\r\n") == 1);
    CHECK(seen.find("OK 4096/20480\r\n") == 0);
    CHECK_FALSE(exists(cardPath("a.wav.part")));
    CHECK_FALSE(exists(cardPath("a.wav")));
    CHECK(crosspad::getPadAnimator().errors == errorsBefore + 1);

    SECTION("the chunk the host had in flight is dropped, not read as commands") {
        const std::string inFlight = "FS_MKDIR " + cardPath("made-by-payload") + "\n" + payload(kChunk - 200);
        CHECK_FALSE(hostSends(inFlight));
        CHECK(replyAfterPause().empty());
        CHECK_FALSE(exists(cardPath("made-by-payload")));
    }

    SECTION("... nor when the drain loop comes to it late") {
        CHECK_FALSE(hostSends("FS_MKDIR " + cardPath("made-by-payload") + "\n", 2 * kQuietUs));
        CHECK(replyAfterPause().empty());
        CHECK_FALSE(exists(cardPath("made-by-payload")));
    }

    SECTION("the next command is answered once the host has been quiet") {
        CHECK(fx_stream_active());
        fake_fx_advance_us(kQuietUs);
        fx_abort_timeout();
        CHECK(hostSends("FS_MKDIR " + cardPath("after-fail")));
        CHECK(replyWith("OK") == "OK\r\n");
        CHECK_FALSE(fx_stream_active());
        rmdir(cardPath("after-fail").c_str());
    }

    SECTION("a chunk a stalled host still owed is dropped to its end, and the next command answered") {
        fake_fx_advance_us(4 * kQuietUs);
        fx_abort_timeout();
        const std::string owed = "le of a line\nFS_MKDIR " + cardPath("made-by-payload") + "\n" + payload(300);
        CHECK_FALSE(hostSends(owed.substr(0, 13)));   // the next USB packet begins with the verb
        CHECK_FALSE(hostSends(owed.substr(13)));
        CHECK(replyAfterPause().empty());
        CHECK_FALSE(exists(cardPath("made-by-payload")));
        fake_fx_advance_us(kQuietUs);
        CHECK_FALSE(hostSends(std::string("\x12\0\xff\n", 4)));
        fake_fx_advance_us(kQuietUs);
        hostSends("FS_");                             // cut by USB: a line begins, nothing to answer yet
        CHECK_FALSE(fx_stream_active());
        CHECK(hostSends("FS_STAT " + cardPath("none")));
        CHECK(replyWith("\r\n") == "FS_ERR stat_2\r\n");
    }

    SECTION("no second error line when the stall check runs") {
        fake_fx_advance_us(20 * 1000 * 1000);
        fx_abort_timeout();
        CHECK_FALSE(fx_stream_active());
        fake_fx_advance_us(20 * 1000 * 1000);
        fx_abort_timeout();
        CHECK(replyAfterPause().empty());
    }

    SECTION("the next upload works") {
        fake_fx_advance_us(kQuietUs);
        const std::string small = payload(1000);
        REQUIRE(hostSends(putLine(small, cardPath("b.wav"))));
        REQUIRE(replyWith("FS_READY") == "FS_READY\r\n");
        hostSends(small);
        CHECK(replyWith("FS_OK").find("FS_OK ") != std::string::npos);
        CHECK(exists(cardPath("b.wav")));
    }

    fake_fx_advance_us(16 * 1000 * 1000);
    fx_abort_timeout();
    REQUIRE_FALSE(fx_stream_active());
}

TEST_CASE("a refused write on the last chunk ends FS_PUT with one error", "[file_transfer]") {
    freshCard();
    const std::string data = payload(2 * kChunk);
    REQUIRE(hostSends(putLine(data, cardPath("a.wav"))));
    REQUIRE(replyWith("FS_READY") == "FS_READY\r\n");

    std::string seen;
    {
        FullCardAt full(2000);
        // Both chunks are on the wire before the host reads the error.
        hostSends(data.substr(0, kChunk));
        hostSends(data.substr(kChunk));
        seen += replyWith("FS_ERR");
        seen += replyAfterPause();
    }
    CHECK(count(seen, "FS_ERR write\r\n") == 1);
    CHECK(count(seen, "FS_ERR") == 1);   // no "no_transfer" after it
    CHECK(count(seen, "FS_OK") == 0);
    CHECK_FALSE(fx_stream_active());     // the announced count arrived
    CHECK_FALSE(exists(cardPath("a.wav")));
    CHECK_FALSE(exists(cardPath("a.wav.part")));
    CHECK(hostSends("FS_MKDIR " + cardPath("after-fail")));
    CHECK(replyWith("OK") == "OK\r\n");
    rmdir(cardPath("after-fail").c_str());
}

TEST_CASE("the next FS_PUT may come while the worker is still ending a refused one", "[file_transfer]") {
    freshCard();
    const std::string data = payload(2 * kChunk), small = payload(1000);
    REQUIRE(hostSends(putLine(data, cardPath("a.wav"))));
    REQUIRE(replyWith("FS_READY") == "FS_READY\r\n");

    std::string seen;
    {
        FullCardAt full(2000);
        // On the worker, before it goes on: the host has read the error and the
        // drain loop has taken its next command.
        fake_fx_on_tx = [&](const std::string &reply) {
            if (reply.find("FS_ERR write") != 0) return;
            while (fx_stream_active()) std::this_thread::yield();   // the last chunk is still coming in
            hostSends(putLine(small, cardPath("b.wav")));
        };
        hostSends(data.substr(0, kChunk));
        hostSends(data.substr(kChunk));
        seen = replyWith("FS_READY\r\n");
        seen += replyAfterPause();
        fake_fx_on_tx = nullptr;
    }
    CHECK(count(seen, "FS_ERR") == 1);   // no "no_transfer" for the upload just begun
    hostSends(small);
    CHECK(replyWith("FS_OK").find("FS_OK ") != std::string::npos);
    CHECK(exists(cardPath("b.wav")));
}

TEST_CASE("a chunk the worker's queue has no room for gives its slot back once", "[file_transfer]") {
    freshCard();
    const std::string data = payload(3 * kChunk);
    // The worker stays in its first reply until the queue has been full for
    // longer than post() waits, and is free again for the abort after it.
    std::atomic<bool> held{false}, go{false};
    fake_fx_on_tx = [&](const std::string &reply) {
        if (reply.find("FS_ERR stat_") != 0) return;
        held = true;
        while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    const std::string ask = "FS_STAT " + cardPath("none");
    REQUIRE(hostSends(ask));
    while (!held) std::this_thread::yield();
    REQUIRE(hostSends(ask));
    REQUIRE(hostSends(ask));
    REQUIRE(hostSends(putLine(data, cardPath("a.wav"))));
    const int extraBefore = fake_fx_extra_gives;
    std::thread release([&] { std::this_thread::sleep_for(std::chrono::milliseconds(1500)); go = true; });
    hostSends(data.substr(0, kChunk));   // the fourth in the queue
    hostSends(data.substr(kChunk, kChunk));
    release.join();
    const std::string seen = replyWith("FS_ERR stall\r\n");
    CHECK(count(seen, "FS_ERR stall\r\n") == 1);
    replyAfterPause();
    fake_fx_on_tx = nullptr;
    CHECK(fake_fx_extra_gives == extraBefore);
    CHECK_FALSE(exists(cardPath("a.wav.part")));
}

TEST_CASE("a file whose tail the card refused at close is not reported stored", "[file_transfer]") {
    freshCard();
    const std::string data = payload(6000);
    REQUIRE(hostSends(putLine(data, cardPath("a.wav"))));
    REQUIRE(replyWith("FS_READY") == "FS_READY\r\n");

    std::string seen;
    {
        FullCardAt full(5000);   // the first chunk fits, the 1904-byte tail does not
        hostSends(data.substr(0, kChunk));
        seen += replyWith("OK 4096");
        hostSends(data.substr(kChunk));
        seen += replyWith("FS_");
        seen += replyAfterPause();
    }
    CHECK(count(seen, "FS_ERR write\r\n") == 1);
    CHECK(count(seen, "FS_OK") == 0);
    CHECK_FALSE(exists(cardPath("a.wav")));
    CHECK_FALSE(exists(cardPath("a.wav.part")));
    fake_fx_advance_us(kQuietUs);
    fx_abort_timeout();
    CHECK_FALSE(fx_stream_active());
}

namespace {

std::string assetsLine(const std::string &image, uint32_t crcFlip = 0) {
    char line[64];
    std::snprintf(line, sizeof(line), "ASSETS_BEGIN %u %08x", static_cast<unsigned>(image.size()),
                  static_cast<unsigned>(crcFlip ^ esp_crc32_le(0, reinterpret_cast<const uint8_t *>(image.data()),
                                                               static_cast<uint32_t>(image.size()))));
    return line;
}

std::string assetsImage(size_t n) {
    std::string image = payload(n);
    image.replace(8, 8, "littlefs");
    return image;
}

/** The rest of a good upload, from the board's ASSETS_READY on. */
void uploadArrives(const std::string &image) {
    for (size_t sent = 0; sent < image.size(); sent += kChunk) hostSends(image.substr(sent, kChunk));
    const std::string end = replyWith("ASSETS_OK\r\n");
    CHECK(count(end, "ASSETS_ERROR") == 0);
    CHECK(count(end, "ASSETS_OK\r\n") == 1);
    CHECK(std::equal(image.begin(), image.end(), fake_fx_assets.begin(),
                     [](char a, uint8_t b) { return static_cast<uint8_t>(a) == b; }));
}

} // namespace

TEST_CASE("ASSETS_BEGIN stores an image", "[file_transfer][assets]") {
    fake_fx_assets.assign(16 * kChunk, 0);
    const std::string image = assetsImage(3 * kChunk + 100);
    REQUIRE(hostSends(assetsLine(image)));
    REQUIRE(replyWith("ASSETS_") == "ASSETS_READY\r\n");
    uploadArrives(image);
}

TEST_CASE("an assets stream given up while the worker erases", "[file_transfer][assets]") {
    fake_fx_assets.assign(16 * kChunk, 0);
    const std::string image = assetsImage(3 * kChunk + 100);
    REQUIRE(hostSends(assetsLine(image)));
    REQUIRE(replyWith("ASSETS_") == "ASSETS_READY\r\n");
    // The first chunk waits behind the erase; the host is gone by its end.
    fake_fx_on_erase = [] {
        fake_fx_on_erase = nullptr;
        fake_fx_advance_us(16 * 1000 * 1000);
        fx_abort_timeout();
    };
    hostSends(image.substr(0, kChunk));
    std::string seen = replyWith("ASSETS_ERROR timeout\r\n");
    seen += replyAfterPause();
    CHECK(count(seen, "ASSETS_ERROR timeout\r\n") == 1);
    CHECK_FALSE(fx_stream_active());

    REQUIRE(hostSends(assetsLine(image)));
    REQUIRE(replyWith("ASSETS_READY\r\n") == "ASSETS_READY\r\n");
    uploadArrives(image);
}

TEST_CASE("an upload begun on the verdict of a rejected one", "[file_transfer][assets]") {
    fake_fx_assets.assign(16 * kChunk, 0);
    const std::string image = assetsImage(3 * kChunk + 100), bad = payload(16);
    // On the worker, before it goes on: the host has read the verdict and the
    // drain loop has taken its next command.
    int again = 3;
    fake_fx_on_tx = [&](const std::string &reply) {
        if (reply.find("ASSETS_ERROR crc_") != 0) return;
        hostSends(--again > 0 ? assetsLine(bad, 1) : assetsLine(image));
    };
    REQUIRE(hostSends(assetsLine(bad, 1)));
    for (int i = 0; i < 3; i++) {
        REQUIRE(replyWith("ASSETS_READY\r\n").find("ASSETS_READY\r\n") != std::string::npos);
        hostSends(bad);
    }
    REQUIRE(replyWith("ASSETS_READY\r\n").find("ASSETS_READY\r\n") != std::string::npos);
    fake_fx_on_tx = nullptr;
    uploadArrives(image);
}

TEST_CASE("replacing a file keeps the old or the new one on the card at every moment", "[file_transfer]") {
    freshCard();
    const std::string before = "the old take", after = "the new take, longer";
    onCard("a.wav", before);
    int looks = 0, gone = 0;
    s_renames.around = [&] {
        const std::string f = read("a.wav"), bak = read("a.wav.bak");
        looks++;
        if (f != before && f != after && bak != before) gone++;
    };

    SECTION("on FatFs, which refuses a name that is taken") {}
    SECTION("over a .bak from an earlier cut") { onCard("a.wav.bak", "older still"); }
    SECTION("on LittleFS, in one step") { s_renames.replaces = true; }

    CHECK(put("a.wav", after).find("FS_OK ") == 0);
    CHECK(looks > 0);
    CHECK(gone == 0);
    CHECK(read("a.wav") == after);
    CHECK_FALSE(exists(cardPath("a.wav.bak")));
    CHECK_FALSE(exists(cardPath("a.wav.part")));
    if (s_renames.replaces) CHECK(s_renames.done == 1);
}

TEST_CASE("an upload the card will not name leaves the old file where it was", "[file_transfer]") {
    freshCard();
    onCard("a.wav", "the old take");
    int from = 1;
    SECTION("no rename works") {}
    SECTION("the old file steps aside, the new one does not go in") { from = 3; }
    // The one that puts the old file back is the fourth, and works.
    s_renames.refuse = [&](int nth) { return from == 1 || nth == from; };

    CHECK(put("a.wav", "the new take") == "FS_ERR rename_5\r\n");
    CHECK(read("a.wav") == "the old take");
    CHECK_FALSE(exists(cardPath("a.wav.bak")));
    CHECK_FALSE(exists(cardPath("a.wav.part")));
}

TEST_CASE("the old file a cut left as .bak stays until the next upload is in", "[file_transfer]") {
    freshCard();
    onCard("a.wav.bak", "the old take");
    onCard("a.wav.part", "the new ta");

    SECTION("the next one goes in, and the .bak goes") {
        CHECK(put("a.wav", "the new take").find("FS_OK ") == 0);
        CHECK(read("a.wav") == "the new take");
        CHECK_FALSE(exists(cardPath("a.wav.bak")));
    }
    SECTION("the next one fails, and the .bak stays") {
        s_renames.refuse = [](int) { return true; };
        CHECK(put("a.wav", "the new take") == "FS_ERR rename_5\r\n");
        CHECK(read("a.wav.bak") == "the old take");
    }
    CHECK_FALSE(exists(cardPath("a.wav.part")));
}

TEST_CASE("a folder is not replaced by an upload of its name", "[file_transfer]") {
    freshCard();
    REQUIRE(mkdir(cardPath("kit").c_str(), 0755) == 0);
    CHECK(put("kit", "a file") == "FS_ERR rename_21\r\n");
    CHECK(std::filesystem::is_directory(cardPath("kit")));
    CHECK_FALSE(exists(cardPath("kit.bak")));
    CHECK_FALSE(exists(cardPath("kit.part")));
    rmdir(cardPath("kit").c_str());
}
