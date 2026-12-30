// SPDX-License-Identifier: GPL-3.0-or-later
// USB MIDI out over the vendored TinyUSB's own MIDI class: a task that
// interrupts another one inside it must neither tear that task's message nor
// leave the port silent. midi_device.c is built with -fsanitize=thread and linked with
// the hooks below instead of the sanitizer's runtime: every memory access in
// it is a point where the test can let another task run.
#include <catch2/catch_test_macros.hpp>

#include "EspTinyUsbMidiTransport.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tusb.h"
#include "class/midi/midi_device.h"
#include "device/usbd_pvt.h"
#include "host_midi.h"
#include "usb_host_midi.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>

extern std::atomic<uint32_t> g_usb_midi_tx_ok;
extern std::atomic<uint32_t> g_usb_midi_tx_fail;

using Bytes = std::vector<uint8_t>;

namespace {

Bytes host;                  ///< every event packet the host took
bool host_reads = true;
thread_local int accesses = -1;                 ///< -1: this thread is not counted
int switch_at = 0;
std::function<void()> other_task;

void access() {
    if (accesses < 0 || ++accesses != switch_at) return;
    other_task();
}

const uint8_t kMidiDesc[] = {
    9, TUSB_DESC_INTERFACE, 0, 0, 2, TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_MIDI_STREAMING, AUDIO_FUNC_PROTOCOL_CODE_UNDEF, 0,
    7, TUSB_DESC_ENDPOINT, 0x01, TUSB_XFER_BULK, 64, 0, 0,
    5, TUSB_DESC_CS_ENDPOINT, 1, 1, 1,
    7, TUSB_DESC_ENDPOINT, 0x81, TUSB_XFER_BULK, 64, 0, 0,
    5, TUSB_DESC_CS_ENDPOINT, 1, 1, 3,
};

midi::EspTinyUsbMidiTransport& usb() {
    static midi::EspTinyUsbMidiTransport t;
    t.begin();
    return t;
}

/// The host enumerates the board.
void enumerate() {
    midid_init();
    REQUIRE(midid_open(0, reinterpret_cast<const tusb_desc_interface_t*>(kMidiDesc), sizeof kMidiDesc) > 0);
    host.clear();
    host_reads = true;
    g_usb_midi_tx_ok = 0;
    g_usb_midi_tx_fail = 0;
}

bool send(const Bytes& message) {
    return usb().send(message.data(), message.size());
}

/// The messages in the packets the host took, as its driver puts them
/// together. A SysEx that another message cut into is counted in @p torn.
std::vector<Bytes> heard(int& torn) {
    static const int kLen[16] = {0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1};
    std::vector<Bytes> out;
    Bytes sysex;
    for (size_t i = 0; i + 4 <= host.size(); i += 4) {
        const uint8_t cin = host[i] & 0x0F;
        const Bytes data(host.begin() + i + 1, host.begin() + i + 1 + kLen[cin]);
        if (cin < 0x4 || cin > 0x7) {
            if (!sysex.empty()) ++torn;
            out.push_back(data);
            continue;
        }
        if (sysex.empty() != (data[0] == 0xF0)) ++torn;
        sysex.insert(sysex.end(), data.begin(), data.end());
        if (cin != 0x4) { out.push_back(sysex); sysex.clear(); }
    }
    if (!sysex.empty()) ++torn;
    return out;
}

/// F0, @p len - 2 data bytes, F7.
Bytes frame(size_t len) {
    Bytes f(len);
    for (size_t i = 0; i < len; ++i) f[i] = static_cast<uint8_t>(i % 100);
    f.front() = 0xF0;
    f.back() = 0xF7;
    return f;
}

bool host_gets(const Bytes& note) {
    host.clear();
    send(note);
    const Bytes packet = {static_cast<uint8_t>(note[0] >> 4), note[0], note[1], note[2]};
    return std::search(host.begin(), host.end(), packet.begin(), packet.end()) != host.end();
}

/// Lets @p second run at every memory access @p first makes in TinyUSB, one
/// after the other; how many of them left the port silent, and in @p torn how
/// many did not bring both messages whole.
int silent_after(const Bytes& first, const Bytes& second, int& points, int& torn) {
    enumerate();
    other_task = [] {};
    switch_at = 0;
    accesses = 0;
    send(first);
    points = accesses;
    accesses = -1;

    int silent = 0;
    for (int at = 1; at <= points; ++at) {
        enumerate();
        std::thread task;
        std::atomic<bool> done{false};
        other_task = [&] {
            task = std::thread([&] { send(second); done = true; });
            while (!done && fake_blocked == 0) std::this_thread::yield();
        };
        switch_at = at;
        accesses = 0;
        send(first);
        accesses = -1;
        if (task.joinable()) task.join();
        int cut = 0;
        auto got = heard(cut);
        auto want = std::vector<Bytes>{first, second};
        std::sort(got.begin(), got.end());
        std::sort(want.begin(), want.end());
        torn += cut > 0 || got != want;

        const uint32_t dropped = g_usb_midi_tx_fail;
        bool heard = false;
        for (int i = 0; i < 4 && !heard; ++i) heard = host_gets({0x90, 60, 100});
        if (!heard) {
            ++silent;
            CHECK(dropped == 0);
            CHECK(g_usb_midi_tx_fail == 0);     // nothing says so
        }
    }
    return silent;
}

} // namespace

extern "C" {
void __tsan_init() {}
void __tsan_func_entry(void*) {}
void __tsan_func_exit() {}
void __tsan_read1(void*) { access(); }
void __tsan_read2(void*) { access(); }
void __tsan_read4(void*) { access(); }
void __tsan_read8(void*) { access(); }
void __tsan_write1(void*) { access(); }
void __tsan_write2(void*) { access(); }
void __tsan_write4(void*) { access(); }
void __tsan_write8(void*) { access(); }
void __tsan_read_range(void*, unsigned long) { access(); }
void __tsan_write_range(void*, unsigned long) { access(); }

bool tud_inited() { return true; }
bool tud_deinit(uint8_t) { return true; }
bool tud_rhport_init(uint8_t, const tusb_rhport_init_t*) { return true; }
void dcd_int_handler(uint8_t) {}
uint32_t tusb_time_millis_api() { return 0; }
bool usbd_edpt_open(uint8_t, const tusb_desc_endpoint_t*) { return true; }
bool usbd_edpt_claim(uint8_t, uint8_t ep) { return tu_edpt_dir(ep) == TUSB_DIR_OUT || host_reads; }
bool usbd_edpt_release(uint8_t, uint8_t) { return true; }
void usbd_edpt_rx_consume(uint8_t, uint8_t) {}
bool usbd_edpt_xfer(uint8_t, uint8_t ep, uint8_t* buffer, uint16_t n, bool) {
    if (tu_edpt_dir(ep) == TUSB_DIR_IN) host.insert(host.end(), buffer, buffer + n);
    return true;
}
uint32_t tuh_midi_packet_read_n(uint8_t, uint8_t*, uint32_t) { return 0; }
uint32_t tuh_midi_packet_write_n(uint8_t, const uint8_t* p, uint32_t n) { host.insert(host.end(), p, p + n); return n; }
uint32_t tuh_midi_write_flush(uint8_t) { return 0; }
bool usbd_edpt_xfer_fifo(uint8_t, uint8_t, tu_fifo_t*, uint16_t, bool) { return false; }
}

TEST_CASE("usb midi out: a task switch inside TinyUSB's writer does not silence the port", "[usb-midi]") {
    const Bytes note = {0x90, 36, 90}, program = {0xC0, 5}, sysex = {0xF0, 0x7D, 0x1D, 1, 2, 3, 0xF7};
    int points = 0, torn = 0;
    CHECK(silent_after(note, note, points, torn) == 0);
    CHECK(points > 20);
    CHECK(silent_after(note, sysex, points, torn) == 0);
    CHECK(silent_after(sysex, note, points, torn) == 0);
    CHECK(silent_after(program, note, points, torn) == 0);
    CHECK(silent_after(note, program, points, torn) == 0);
    CHECK(torn == 0);
}

TEST_CASE("usb midi out: a note never lands inside a SysEx frame", "[usb-midi]") {
    // More packets than one write to TinyUSB carries, so there are places between two of them.
    const Bytes note = {0x90, 36, 90}, sysex = frame(248);
    int points = 0, torn = 0;
    CHECK(silent_after(sysex, note, points, torn) == 0);
    CHECK(points > 20);
    CHECK(torn == 0);
    CHECK(silent_after(sysex, frame(100), points, torn) == 0);
    CHECK(torn == 0);
}

TEST_CASE("usb midi out: every length comes out as it went in", "[usb-midi]") {
    enumerate();
    std::vector<Bytes> sent = {{0x90, 60, 100}, {0xC3, 9}, {0xE0, 0, 64}};
    for (size_t len : {2, 3, 4, 5, 6, 7, 47, 48, 49, 50, 256}) sent.push_back(frame(len));
    for (const Bytes& m : sent) REQUIRE(send(m));
    int torn = 0;
    CHECK(heard(torn) == sent);
    CHECK(torn == 0);
    CHECK(g_usb_midi_tx_ok == sent.size());
}

TEST_CASE("usb midi out: a full FIFO takes a whole frame or nothing of it, and a note does not wait for it", "[usb-midi]") {
    enumerate();
    host_reads = false;
    const Bytes note = {0x90, 60, 100}, sysex = frame(248);         // 83 packets
    while (tud_midi_n_write_available(0) >= 4 * 80) REQUIRE(send(note));
    const uint32_t room = tud_midi_n_write_available(0);
    int notes = 0, waits = 0;
    fake_delays = 0;
    fake_on_delay = [&] {                                           // the frame waits: another task plays
        std::thread([&] { fake_delays = 0; notes += send(note); waits += fake_delays; }).join();
    };
    CHECK_FALSE(send(sysex));
    fake_on_delay = nullptr;
    CHECK(fake_delays == 3);
    CHECK(notes == 3);
    CHECK(waits == 0);
    CHECK(room - tud_midi_n_write_available(0) == 3 * 4);           // the notes, and no piece of the frame
    CHECK(g_usb_midi_tx_fail == 1);
}

TEST_CASE("usb midi out: a frame waits a bounded time while other messages take the room", "[usb-midi]") {
    enumerate();
    host_reads = false;
    const Bytes note = {0x90, 60, 100}, sysex = frame(248);         // 83 packets
    const auto fill = [&](uint32_t left) { while (tud_midi_n_write_available(0) / 4 > left) send(note); };
    const auto host_takes = [] {                                    // one transfer: 16 packets
        host_reads = true;
        midid_xfer_cb(0, 0x81, XFER_RESULT_SUCCESS, 64);
        host_reads = false;
    };

    // The room grows on every second look and never reaches the frame's.
    fill(0);
    int look = 0;
    fake_delays = 0;
    fake_on_delay = [&] {
        if (++look > 300) return;                                   // ends the case whatever the code does
        if (look % 2) host_takes(); else fill(0);
    };
    CHECK_FALSE(send(sysex));
    fake_on_delay = nullptr;
    CHECK(fake_delays <= 20);
    CHECK(g_usb_midi_tx_fail == 1);

    // That host reads: a note still waits for it.
    fill(0);
    fake_delays = 0;
    fake_on_delay = host_takes;
    CHECK(send(note));
    CHECK(fake_delays == 1);

    // Others take half of what the host makes free: the frame gets its turn.
    fake_on_delay = nullptr;
    fill(0);
    host.clear();
    fake_delays = 0;
    fake_on_delay = [&] {
        host_takes();
        for (int i = 0; i < 8; ++i) send(note);
    };
    CHECK(send(sysex));
    fake_on_delay = nullptr;
    CHECK(fake_delays == 11);
}

TEST_CASE("usb midi out: a host that reads is waited for although others take all the room it makes", "[usb-midi]") {
    enumerate();
    host_reads = false;
    const Bytes note = {0x90, 60, 100}, sysex = frame(248);
    const auto fill = [&] { while (tud_midi_n_write_available(0) >= 4) send(note); };
    const auto host_takes_others_fill = [&] {
        host_reads = true;
        midid_xfer_cb(0, 0x81, XFER_RESULT_SUCCESS, 64);
        host_reads = false;
        fill();
    };
    fill();
    fake_delays = 0;
    fake_on_delay = host_takes_others_fill;
    CHECK_FALSE(send(sysex));
    CHECK(fake_delays == 20);

    fake_delays = 0;                                                // the next note is not dropped at once
    int looks = 0;
    fake_on_delay = [&] {
        if (++looks < 5) return host_takes_others_fill();
        host_reads = true;
        midid_xfer_cb(0, 0x81, XFER_RESULT_SUCCESS, 64);
        host_reads = false;
    };
    CHECK(send(note));
    fake_on_delay = nullptr;
    CHECK(fake_delays == 5);
}

TEST_CASE("usb midi out: as a USB host, the bytes the device took are counted and waited for", "[usb-midi]") {
    enumerate();
    send({0x90, 60, 100});
    midid_xfer_cb(0, 0x81, XFER_RESULT_SUCCESS, 4);
    const uint32_t before = midi::EspTinyUsbMidiTransport::sentBytes();
    midi::EspTinyUsbMidiTransport::setTxBlocked(true);
    usb_host_midi_init();
    CHECK(midi::EspTinyUsbMidiTransport::sentBytes() == before);     // goes on from there
    tuh_midi_mount_cb_t device = {};
    device.rx_cable_count = device.tx_cable_count = 1;
    tuh_midi_mount_cb(0, &device);
    host.clear();
    const Bytes note = {0x90, 60, 100};
    CHECK(send(note));
    usb_host_midi_pump();
    CHECK(host == Bytes{0x09, 0x90, 60, 100});
    CHECK(midi::EspTinyUsbMidiTransport::sentBytes() == before);     // handed over, not taken yet
    tuh_midi_tx_cb(0, 4);
    CHECK(midi::EspTinyUsbMidiTransport::sentBytes() == before + 4);

    // The device takes 16 packets a millisecond and other tasks fill the queue again.
    const auto fill = [&] { while (midi::EspTinyUsbMidiTransport::room() > 0) send(note); };
    fill();
    fake_delays = 0;
    fake_on_delay = [&] { tuh_midi_tx_cb(0, 64); };
    CHECK_FALSE(send(frame(248)));
    fake_on_delay = nullptr;
    CHECK(fake_delays == 20);

    usb_host_midi_deinit();
    midi::EspTinyUsbMidiTransport::setTxBlocked(false);
    CHECK(midi::EspTinyUsbMidiTransport::sentBytes() == before + 4 + 20 * 64);
}

TEST_CASE("usb midi out: a host that does not read costs one wait, then none", "[usb-midi]") {
    enumerate();
    host_reads = false;
    const Bytes note = {0x90, 60, 100};
    while (tud_midi_n_write_available(0) >= 4) REQUIRE(send(note));
    fake_delays = 0;
    CHECK_FALSE(send(note));
    CHECK(fake_delays == 3);
    CHECK_FALSE(send(note));
    CHECK(fake_delays == 3);
}

TEST_CASE("usb midi out: nothing is written once the port is closed", "[usb-midi]") {
    enumerate();
    midi::EspTinyUsbMidiTransport::setTxBlocked(true);
    CHECK_FALSE(send({0x90, 60, 100}));
    CHECK(midi::EspTinyUsbMidiTransport::room() == 0);
    midi::EspTinyUsbMidiTransport::setTxBlocked(false);
    CHECK(host.empty());
    CHECK(send({0x90, 60, 100}));
}

TEST_CASE("usb midi out: a host that does not read is counted once the FIFO is full", "[usb-midi]") {
    enumerate();
    host_reads = false;
    for (int i = 0; i < 256; ++i) send({0x90, 60, 100});
    CHECK(g_usb_midi_tx_ok == 256);
    CHECK(g_usb_midi_tx_fail == 0);
    for (int i = 0; i < 5; ++i) send({0x90, 60, 100});
    CHECK(g_usb_midi_tx_fail == 5);
}

TEST_CASE("usb midi out: bytes the host took are counted over enumerations", "[usb-midi]") {
    enumerate();
    const uint32_t before = tud_midi_n_sent_bytes(0);
    send({0x90, 60, 100});
    CHECK(tud_midi_n_sent_bytes(0) == before);      // handed over, not taken yet
    CHECK(midid_xfer_cb(0, 0x81, XFER_RESULT_SUCCESS, 4));
    enumerate();
    CHECK(tud_midi_n_sent_bytes(0) == before + 4);
}
