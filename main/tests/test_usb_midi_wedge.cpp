// SPDX-License-Identifier: GPL-3.0-or-later
// USB MIDI out over the vendored TinyUSB's own MIDI class: a task that
// interrupts another one inside tud_midi_stream_write() must not leave the
// port silent. midi_device.c is built with -fsanitize=thread and linked with
// the hooks below instead of the sanitizer's runtime: every memory access in
// it is a point where the test can let another task run.
#include <catch2/catch_test_macros.hpp>

#include "EspTinyUsbMidiTransport.h"
#include "freertos/semphr.h"
#include "tusb.h"
#include "class/midi/midi_device.h"
#include "device/usbd_pvt.h"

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

/// As the MIDI library does it: a byte at a time.
void send(const Bytes& message) {
    for (uint8_t b : message) usb().write(b);
}

bool host_gets(const Bytes& note) {
    host.clear();
    send(note);
    const Bytes packet = {static_cast<uint8_t>(note[0] >> 4), note[0], note[1], note[2]};
    return std::search(host.begin(), host.end(), packet.begin(), packet.end()) != host.end();
}

/// Lets @p second run at every memory access @p first makes in TinyUSB, one
/// after the other; how many of them left the port silent.
int silent_after(const Bytes& first, const Bytes& second, int& points) {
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
bool usbd_edpt_xfer_fifo(uint8_t, uint8_t, tu_fifo_t*, uint16_t, bool) { return false; }
}

TEST_CASE("usb midi out: a task switch inside TinyUSB's writer does not silence the port", "[usb-midi]") {
    const Bytes note = {0x90, 36, 90}, program = {0xC0, 5}, sysex = {0xF0, 0x7D, 0x1D, 1, 2, 3, 0xF7};
    int points = 0;
    CHECK(silent_after(note, note, points) == 0);
    CHECK(points > 20);
    CHECK(silent_after(note, sysex, points) == 0);
    CHECK(silent_after(sysex, note, points) == 0);
    CHECK(silent_after(program, note, points) == 0);
    CHECK(silent_after(note, program, points) == 0);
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
