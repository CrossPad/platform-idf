// SPDX-License-Identifier: GPL-3.0-or-later
// What a firmware switch leaves in NVS (crosspad-fw/include/switch_settings.h), over
// the board's own settings queue and an NVS in memory.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "NvsWriteQueue.hpp"
#include "switch_settings.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using crosspad::NvsKind;
using crosspad::NvsQueueSink;
using crosspad::NvsWriteQueue;

namespace {

/// The board: flash outlives a boot, the queue does not.
struct Fake {
    static inline std::map<std::string, int> flash;
    static inline std::string pending;
    static inline std::unique_ptr<NvsWriteQueue> queue;
    static inline std::vector<unsigned char> table;
    static inline uint64_t now;
    static inline bool refuses;                    ///< NVS takes no value
    static inline std::function<void()> on_flush;  ///< another task, while the values are written
    static inline std::function<void()> on_lock;   ///< another task that has the lock first
    static inline bool locked;

    static void hold(bool on) { queue->hold(on); }
    static bool flush()
    {
        CHECK_FALSE(locked);
        queue->flushAll();
        if (on_flush) on_flush();
        return queue->pending() == 0;
    }
    static void lock()
    {
        REQUIRE_FALSE(locked);
        if (on_lock) std::exchange(on_lock, nullptr)();
        locked = true;
    }
    static void unlock() { locked = false; }
    static bool erasePending()
    {
        CHECK(locked);
        CHECK(queue->pending() == 0);
        pending.clear();
        return true;
    }

    static void restart()
    {
        NvsQueueSink sink;
        sink.open = [](void*, const char*) { return true; };
        sink.write = [](void*, const char*, NvsKind, const char* key, int32_t v) {
            if (refuses) return false;
            flash[key] = v;
            return true;
        };
        table.assign(NvsWriteQueue::tableBytes(16) + 64, 0);
        void* at = table.data();
        size_t room = table.size();
        std::align(NvsWriteQueue::kTableAlign, NvsWriteQueue::tableBytes(16), at, room);
        queue = std::make_unique<NvsWriteQueue>(at, 16, [](void*) { return now; }, nullptr, sink);
    }
    static void device()
    {
        flash = {{"home_kit", 1}, {"vol", 40}};    // the firmware that ran before
        pending = "new-1.0";
        now = 0;
        refuses = locked = false;
        on_flush = on_lock = nullptr;
        restart();
    }
    static void save(const char* key, int v) { queue->put("cfg", key, NvsKind::U8, v); }
    /// Ten seconds go by, and what is due is written.
    static void runs()
    {
        now += 2 * NvsWriteQueue::kQuietUs;
        queue->flushDue();
    }
};

const std::map<std::string, int> kBefore = {{"home_kit", 1}, {"vol", 40}};

} // namespace

TEST_CASE("switch settings: a trial that fails leaves NVS alone, with nothing imported either", "[switch-settings]") {
    Fake::device();
    SwitchSettings<Fake> s;
    s.boot(true);
    Fake::save("home_kit", 2);          // the boot itself, before the card is up
    SECTION("no settings.json in the package") {}
    SECTION("settings imported") { Fake::save("vol", 90); s.imported(); }
    Fake::runs();
    Fake::queue->flushAll();            // the hook every restart runs
    CHECK(Fake::flash == kBefore);
    CHECK(Fake::pending == "new-1.0");
}

TEST_CASE("switch settings: a trial that confirms keeps what was set during it", "[switch-settings]") {
    Fake::device();
    SwitchSettings<Fake> s;
    s.boot(true);
    Fake::save("home_kit", 2);
    Fake::save("vol", 55);              // the player, after an OTA over USB
    Fake::runs();
    s.confirmed();
    CHECK(s.settle());
    CHECK(Fake::flash == std::map<std::string, int>{{"home_kit", 2}, {"vol", 55}});
}

TEST_CASE("switch settings: pending stays until the import is on flash", "[switch-settings]") {
    Fake::device();
    SwitchSettings<Fake> s;
    const bool trial = GENERATE(true, false);
    CAPTURE(trial);
    s.boot(trial);
    Fake::save("vol", 90);
    s.imported();
    if (trial) s.confirmed();

    Fake::refuses = true;
    CHECK_FALSE(s.settle());
    CHECK(Fake::pending == "new-1.0");  // a power cut now: the next boot imports again

    Fake::refuses = false;
    CHECK(s.settle());
    CHECK(Fake::flash["vol"] == 90);
    CHECK(Fake::pending.empty());
    CHECK(s.settle());                  // nothing left to do
}

TEST_CASE("switch settings: a switch requested meanwhile keeps its own pending", "[switch-settings]") {
    Fake::device();
    SwitchSettings<Fake> s;
    s.boot(true);
    Fake::save("vol", 90);
    s.imported();
    s.confirmed();
    const auto switch_back = [&] { Fake::pending = "old-0.9"; s.switched(); };
    SECTION("during the flush") { Fake::on_flush = switch_back; }
    SECTION("right before the erase") { Fake::on_lock = switch_back; }
    CHECK(s.settle());
    CHECK(Fake::flash["vol"] == 90);
    CHECK(Fake::pending == "old-0.9");
}
