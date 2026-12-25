// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include "EspTinyUsbMidiTransport.h"
#include "freertos/task.h"
#include "tusb.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

extern std::atomic<uint32_t> g_usb_midi_tx_ok;
extern std::atomic<uint32_t> g_usb_midi_tx_fail;

using Usb = midi::EspTinyUsbMidiTransport;
using Bytes = std::vector<uint8_t>;
using namespace std::chrono_literals;

namespace {

/// TinyUSB's MIDI IN endpoint: 1024 B of event packets, each write atomic by
/// itself, and a host that takes them out.
struct Port {
    std::mutex m;
    std::deque<uint8_t> fifo;
    Bytes host;                    ///< all packets the host took
    std::atomic<bool> mounted{true};
    size_t size = 1024;
    std::atomic<int> writes{0};

    void drain(size_t packets) {
        std::lock_guard<std::mutex> lock(m);
        for (size_t i = 0; i < packets * 4 && !fifo.empty(); ++i) {
            host.push_back(fifo.front());
            fifo.pop_front();
        }
    }
} port;

/// The messages in the packets as a host's driver puts them together. A SysEx
/// that another message cut into is counted in @p torn.
std::vector<Bytes> messages(const Bytes& packets, int& torn) {
    static const int kLen[16] = {0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1};
    std::vector<Bytes> out;
    Bytes sysex;
    for (size_t i = 0; i + 4 <= packets.size(); i += 4) {
        const uint8_t cin = packets[i] & 0x0F;
        const Bytes data(packets.begin() + i + 1, packets.begin() + i + 1 + kLen[cin]);
        if (cin >= 0x4 && cin <= 0x7) {
            if (sysex.empty() != (data[0] == 0xF0)) ++torn;
            sysex.insert(sysex.end(), data.begin(), data.end());
            if (cin != 0x4) { out.push_back(sysex); sysex.clear(); }
        } else {
            if (!sysex.empty()) ++torn;
            out.push_back(data);
        }
    }
    if (!sysex.empty()) ++torn;
    return out;
}

Bytes frame(uint8_t tag, size_t len) {
    Bytes f(len, tag);
    f.front() = 0xF0;
    f.back() = 0xF7;
    return f;
}

void fresh(size_t size = 1024) {
    Usb::setTxBlocked(false);
    port.fifo.clear();
    port.host.clear();
    port.mounted = true;
    port.size = 1024;
    port.writes = 0;
    const uint8_t cc[3] = {0xB0, 0, 0};
    Usb::send(cc, 3);              // the host reads again, whatever the last test left
    port.fifo.clear();
    port.size = size;
    g_usb_midi_tx_ok = 0;
    g_usb_midi_tx_fail = 0;
}

} // namespace

bool tud_midi_mounted() { return port.mounted; }
uint32_t tud_midi_available() { return 0; }
bool tud_midi_packet_read(uint8_t*) { return false; }
uint32_t tud_midi_n_write_available(uint8_t) {
    std::lock_guard<std::mutex> lock(port.m);
    return static_cast<uint32_t>(port.size - port.fifo.size());
}
uint32_t tud_midi_n_packet_write_n(uint8_t, const uint8_t packets[], uint32_t n) {
    ++port.writes;
    std::lock_guard<std::mutex> lock(port.m);
    const uint32_t fits = std::min<uint32_t>(n, static_cast<uint32_t>((port.size - port.fifo.size()) / 4));
    port.fifo.insert(port.fifo.end(), packets, packets + fits * 4);
    return fits;
}

TEST_CASE("usb midi out: every length comes out as it went in", "[usb-midi]") {
    fresh();
    std::vector<Bytes> sent = {{0x90, 60, 100}, {0xC3, 9}, {0xE0, 0, 64}};
    for (size_t len : {2, 3, 4, 5, 6, 7, 47, 48, 49, 50, 361}) sent.push_back(frame(0x11, len));
    for (const Bytes& m : sent) REQUIRE(Usb::send(m.data(), m.size()));
    port.drain(1000);
    int torn = 0;
    CHECK(messages(port.host, torn) == sent);
    CHECK(torn == 0);
    CHECK(g_usb_midi_tx_ok == sent.size());
}

TEST_CASE("usb midi out: four tasks' messages leave whole", "[usb-midi]") {
    fresh();
    std::atomic<int> running{4};
    auto sender = [&](std::vector<Bytes> what) {
        for (int i = 0; i < 1500; ++i) Usb::send(what[i % what.size()].data(), what[i % what.size()].size());
        --running;
    };
    std::thread a(sender, std::vector<Bytes>{{0x90, 1, 1}, {0x80, 1, 1}});
    std::thread b(sender, std::vector<Bytes>{{0x91, 2, 2}, {0xA1, 2, 2}});
    std::thread c(sender, std::vector<Bytes>{frame(0x21, 361), frame(0x22, 40)});
    std::thread d(sender, std::vector<Bytes>{frame(0x31, 248), frame(0x32, 8)});
    while (running) { port.drain(64); std::this_thread::yield(); }
    a.join(); b.join(); c.join(); d.join();
    port.drain(1000);

    int torn = 0, wrong = 0;
    const auto got = messages(port.host, torn);
    for (const Bytes& m : got) {
        const uint8_t tag = m[1];
        for (size_t i = 1; i < m.size() - (m[0] == 0xF0 ? 1 : 0); ++i) wrong += m[i] != tag;
        if (m[0] == 0xF0) {
            const size_t len = tag == 0x21 ? 361 : tag == 0x22 ? 40 : tag == 0x31 ? 248 : 8;
            wrong += m.size() != len;
        }
    }
    CHECK(torn == 0);
    CHECK(wrong == 0);
    CHECK(got.size() == g_usb_midi_tx_ok);
    CHECK(g_usb_midi_tx_ok + g_usb_midi_tx_fail == 4 * 1500u);
}

TEST_CASE("usb midi out: a full port gets a whole message or none", "[usb-midi]") {
    fresh(100);
    const Bytes big = frame(0x11, 361), note = {0x90, 60, 100};
    CHECK_FALSE(Usb::send(big.data(), big.size()));   // more than it ever takes
    CHECK(port.fifo.empty());
    for (int i = 0; i < 25; ++i) CHECK(Usb::send(note.data(), 3));
    CHECK_FALSE(Usb::send(note.data(), 3));
    CHECK(port.fifo.size() == 100);
    CHECK(g_usb_midi_tx_fail == 2);
}

TEST_CASE("usb midi out: a host that does not read costs one wait, then none", "[usb-midi]") {
    fresh(4);
    const Bytes note = {0x90, 60, 100};
    REQUIRE(Usb::send(note.data(), 3));
    const auto waits = [&] {
        fake_delays = 0;
        CHECK_FALSE(Usb::send(note.data(), 3));
        return fake_delays;
    };
    CHECK(waits() == 3);
    CHECK(waits() == 0);
    port.drain(1);
    CHECK(Usb::send(note.data(), 3));
}

TEST_CASE("usb midi out: a note does not wait behind a SysEx that waits for room", "[usb-midi]") {
    fresh(200);
    const Bytes note = {0x90, 60, 100}, big = frame(0x11, 148);   // 50 packets, the whole port
    REQUIRE(Usb::send(note.data(), 3));
    std::future<bool> other;
    bool during = false;
    fake_on_delay = [&] {                    // the SysEx waits: another task plays
        if (other.valid()) return;
        other = std::async(std::launch::async, [&] { return Usb::send(note.data(), 3); });
        during = other.wait_for(2s) == std::future_status::ready;
    };
    Usb::send(big.data(), big.size());
    fake_on_delay = nullptr;
    REQUIRE(other.valid());
    CHECK(during);
    CHECK(other.get());
}

TEST_CASE("usb midi out: nothing is written once the port is closed", "[usb-midi]") {
    fresh();
    std::atomic<bool> stop{false};
    std::thread plays([&] { const Bytes n = {0x90, 60, 100}; while (!stop) { Usb::send(n.data(), 3); port.drain(9); } });
    std::this_thread::sleep_for(5ms);
    Usb::setTxBlocked(true);
    const int writes = port.writes;
    CHECK(Usb::room() == 0);
    std::this_thread::sleep_for(5ms);
    CHECK(port.writes == writes);
    stop = true;
    plays.join();
    Usb::setTxBlocked(false);
}
