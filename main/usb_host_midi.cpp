#include "usb_host_midi.h"
#include "EspTinyUsbMidiTransport.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "tusb.h"
#include <atomic>
#include <cstring>

static const char *TAG = "usb_host_midi";

namespace {

/* A burst of notes from a whole pad grid, or a SysEx reply, with room to
 * spare: the host task empties both every pass, at least once a millisecond. */
constexpr UBaseType_t kQueueDepth = 128;

struct Message {
    uint8_t len;
    uint8_t data[3];
};

QueueHandle_t s_rx;   // USB-MIDI event packets from the device, 4 bytes each
QueueHandle_t s_tx;   // messages for the device, as the transport hands them over
std::atomic<bool> s_mounted{false};
std::atomic<uint32_t> s_in, s_out, s_dropped;

// The host task's alone.
uint8_t s_idx;
bool s_canSend;         // the device has a cable to send to
Message s_pending;      // taken from s_tx, not yet all in TinyUSB's FIFO
uint8_t s_pendingOff;

bool host_mounted()
{
    return s_mounted.load(std::memory_order_acquire);
}

bool host_packet_read(uint8_t packet[4])
{
    return xQueueReceive(s_rx, packet, 0) == pdTRUE;
}

uint32_t host_stream_write(const uint8_t *data, uint32_t length)
{
    Message m = {};
    if (length == 0 || length > sizeof(m.data)) return 0;
    m.len = (uint8_t)length;
    memcpy(m.data, data, length);
    if (xQueueSend(s_tx, &m, 0) != pdTRUE) {
        s_dropped.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    return length;
}

const midi::EspTinyUsbMidiTransport::Backend kBackend = {
    host_mounted, host_packet_read, host_stream_write,
};

}  // namespace

extern "C" void usb_host_midi_init(void)
{
    // Made once and kept: a sender that got past the TX gate may still be in a queue call.
    if (!s_rx) s_rx = xQueueCreate(kQueueDepth, 4);
    if (!s_tx) s_tx = xQueueCreate(kQueueDepth, sizeof(Message));
    configASSERT(s_rx && s_tx);
    xQueueReset(s_rx);
    xQueueReset(s_tx);
    midi::EspTinyUsbMidiTransport::setBackend(kBackend);
    // Closed while the device stack was released; the host backend takes it from here.
    midi::EspTinyUsbMidiTransport::setTxBlocked(false);
}

extern "C" void usb_host_midi_deinit(void)
{
    midi::EspTinyUsbMidiTransport::setTxBlocked(true);
    s_mounted.store(false, std::memory_order_release);
    midi::EspTinyUsbMidiTransport::useDeviceBackend();
}

extern "C" void usb_host_midi_pump(void)
{
    if (!s_mounted.load(std::memory_order_relaxed)) return;

    uint8_t packet[4];
    while (uxQueueSpacesAvailable(s_rx) > 0 && tuh_midi_packet_read_n(s_idx, packet, sizeof(packet)) == 4) {
        xQueueSend(s_rx, packet, 0);
        s_in.fetch_add(1, std::memory_order_relaxed);
    }

    if (!s_canSend) {
        xQueueReset(s_tx);
        return;
    }
    for (;;) {
        if (s_pendingOff == s_pending.len) {
            if (xQueueReceive(s_tx, &s_pending, 0) != pdTRUE) break;
            s_pendingOff = 0;
            s_out.fetch_add(1, std::memory_order_relaxed);
        }
        const uint32_t n = tuh_midi_stream_write(s_idx, 0, s_pending.data + s_pendingOff, s_pending.len - s_pendingOff);
        s_pendingOff = (uint8_t)(s_pendingOff + n);
        if (s_pendingOff < s_pending.len) break;   // TinyUSB's FIFO is full: the rest next pass
    }
    tuh_midi_write_flush(s_idx);
}

extern "C" void usb_host_midi_counts(uint32_t *in, uint32_t *out, uint32_t *dropped)
{
    *in = s_in.load(std::memory_order_relaxed);
    *out = s_out.load(std::memory_order_relaxed);
    *dropped = s_dropped.load(std::memory_order_relaxed);
}

extern "C" void tuh_midi_mount_cb(uint8_t idx, const tuh_midi_mount_cb_t *info)
{
    ESP_LOGI(TAG, "MIDI device mounted: idx %u addr %u, %u cable(s) in, %u out", idx, info->daddr,
             info->rx_cable_count, info->tx_cable_count);
    s_idx = idx;
    s_canSend = info->tx_cable_count > 0;
    s_pending = Message{};
    s_pendingOff = 0;
    xQueueReset(s_rx);
    xQueueReset(s_tx);
    s_mounted.store(true, std::memory_order_release);
}

extern "C" void tuh_midi_umount_cb(uint8_t idx)
{
    ESP_LOGI(TAG, "MIDI device unmounted: idx %u", idx);
    if (idx == s_idx) s_mounted.store(false, std::memory_order_release);
}
