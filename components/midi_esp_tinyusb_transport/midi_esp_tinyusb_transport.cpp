#include "EspTinyUsbMidiTransport.h"
#include <atomic>
#include "tusb.h"
#include "device/usbd.h"
#include "class/midi/midi_device.h"
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char* TAG = "ESP_TINYUSB_MIDI";
/* Messages that went into the port's FIFO whole vs. were dropped whole
 * (PAD_STATS usb_tx / usb_drop). In the FIFO is not at the host: a bus reset
 * empties it, and a message cut by one stays counted as sent. */
std::atomic<uint32_t> g_usb_midi_tx_ok{0};
std::atomic<uint32_t> g_usb_midi_tx_fail{0};
/* Set when a send gave up on a full FIFO, cleared by the next one that fits:
 * the host is not reading MIDI IN, so do not wait for it. */
static std::atomic<bool> s_host_deaf{false};
/* The longest a message waits for room, in ticks (1 ms), whatever the FIFO
 * does meanwhile. Longer than a host that takes one 64-byte packet a
 * millisecond needs to empty all of it. */
static constexpr int kMaxWaitTicks = 20;

/* One writer in the FIFO at a time: held to look for room and to copy a
 * message in, never while waiting for the host. */
static SemaphoreHandle_t tx_mutex()
{
    static StaticSemaphore_t buf;
    static SemaphoreHandle_t m = xSemaphoreCreateMutexStatic(&buf);
    return m;
}

namespace {
struct TxLock {
    TxLock()  { xSemaphoreTake(tx_mutex(), portMAX_DELAY); }
    ~TxLock() { xSemaphoreGive(tx_mutex()); }
    TxLock(const TxLock&) = delete;
    TxLock& operator=(const TxLock&) = delete;
};
}

BEGIN_MIDI_NAMESPACE

static bool device_mounted()
{
    return tud_midi_mounted();
}

static bool device_packet_read(uint8_t packet[4])
{
    return tud_midi_available() && tud_midi_packet_read(packet);
}

static uint32_t device_room()
{
    return tud_midi_n_write_available(0) / 4;
}

static void device_packet_write(const uint8_t *packets, uint32_t count)
{
    tud_midi_n_packet_write_n(0, packets, count);
}

static uint32_t device_taken()
{
    return tud_midi_n_sent_bytes(0);
}

static const EspTinyUsbMidiTransport::Backend s_device_backend = {
    device_mounted, device_packet_read, device_room, device_packet_write, device_taken,
};
static std::atomic<const EspTinyUsbMidiTransport::Backend *> s_backend{&s_device_backend};
static uint32_t s_sent_before;   // what the backends before this one add to its count; under the lock

static const EspTinyUsbMidiTransport::Backend &backend()
{
    return *s_backend.load(std::memory_order_acquire);
}

void EspTinyUsbMidiTransport::setBackend(const Backend &b)
{
    const TxLock lock;
    s_sent_before += backend().taken() - b.taken();
    s_backend.store(&b, std::memory_order_release);
}

void EspTinyUsbMidiTransport::useDeviceBackend()
{
    setBackend(s_device_backend);
}

uint32_t EspTinyUsbMidiTransport::sentBytes()
{
    const TxLock lock;
    return s_sent_before + backend().taken();
}

// Static member definitions
QueueHandle_t EspTinyUsbMidiTransport::usb_midi_rx_queue = NULL;
bool EspTinyUsbMidiTransport::queue_initialized = false;
bool EspTinyUsbMidiTransport::usb_midi_connected = false;

// Static member initialization
bool EspTinyUsbMidiTransport::thruActivated = false;
volatile bool EspTinyUsbMidiTransport::tx_blocked = false;

void EspTinyUsbMidiTransport::setTxBlocked(bool blocked)
{
    const TxLock lock;   // a message being copied in is in before this returns
    tx_blocked = blocked;
}

bool EspTinyUsbMidiTransport::txBlocked()
{
    return tx_blocked;
}

EspTinyUsbMidiTransport::EspTinyUsbMidiTransport()
    : initialized(false)
{
    ESP_LOGI(TAG, "EspTinyUsbMidiTransport constructor called");
}

EspTinyUsbMidiTransport::~EspTinyUsbMidiTransport()
{
    if (initialized) {
        end();
    }
}

esp_err_t EspTinyUsbMidiTransport::initMidiQueue()
{
    if (!queue_initialized) {
        usb_midi_rx_queue = xQueueCreate(USB_MIDI_QUEUE_SIZE, sizeof(uint8_t));
        if (usb_midi_rx_queue == NULL) {
            ESP_LOGE(TAG, "Failed to create USB MIDI receive queue");
            return ESP_FAIL;
        }
        queue_initialized = true;
        ESP_LOGI(TAG, "USB MIDI receive queue initialized");
    }
    return ESP_OK;
}

void EspTinyUsbMidiTransport::deinitMidiQueue()
{
    if (queue_initialized && usb_midi_rx_queue != NULL) {
        vQueueDelete(usb_midi_rx_queue);
        usb_midi_rx_queue = NULL;
        queue_initialized = false;
        ESP_LOGI(TAG, "USB MIDI receive queue deinitialized");
    }
}

/* What the port can take now for a message of @p count packets: the room, or
 * -1 when it is closed. The caller holds the lock. */
static int32_t room_locked(const EspTinyUsbMidiTransport::Backend &b)
{
    return EspTinyUsbMidiTransport::txBlocked() || !b.mounted() ? -1 : (int32_t)b.room();
}

/* A message as USB-MIDI event packets, at most 16 on the stack at a time. The
 * caller holds the lock and has found room for all of them. */
static void put_locked(const EspTinyUsbMidiTransport::Backend &b, const uint8_t *message, size_t length)
{
    uint8_t packets[16 * 4];
    size_t n = 0;
    const bool sysex = message[0] == 0xF0;
    for (size_t i = 0; i < length; i += 3) {
        const size_t left = length - i;
        packets[n]     = !sysex ? message[0] >> 4 : left > 3 ? 0x4 : (uint8_t)(0x4 + left);
        packets[n + 1] = message[i];
        packets[n + 2] = left > 1 ? message[i + 1] : 0;
        packets[n + 3] = left > 2 ? message[i + 2] : 0;
        n += 4;
        if (n == sizeof packets || left <= 3) {
            b.packetWrite(packets, n / 4);
            n = 0;
        }
    }
}

bool EspTinyUsbMidiTransport::send(const uint8_t *message, size_t length)
{
    if (length == 0 || message[0] < 0x80) return false;
    const bool channel_msg = message[0] < 0xF0;
    if (channel_msg ? length > 3 : (message[0] != 0xF0 || message[length - 1] != 0xF7)) return false;
    const int32_t need = (int32_t)((length + 2) / 3);

    // The FIFO holds 256 packets, two of the longest frames. While the host
    // drains it, wait for room; when no host is listening (USB enumerated, the
    // FIFO stays full) give up after three ticks without any.
    //
    // A host that enumerated MIDI but never reads it (a phone without a MIDI
    // app, a PC that only takes the audio) keeps the FIFO full for good, and
    // those ticks were in front of the next pad's note in uartLoop. So once a
    // send has given up, a channel message tries once and is dropped until one
    // fits again.
    //
    // Whether it reads is told by the bytes it took, not by the room: other
    // tasks may fill all of that before this one looks again. Such a wait ends
    // at kMaxWaitTicks and drops this message only.
    uint8_t stalled_ticks = channel_msg && s_host_deaf.load(std::memory_order_relaxed) ? 3 : 0;
    uint32_t taken_before = 0;
    for (int waited = 0;; ++waited) {
        {
            const TxLock lock;
            const Backend &b = backend();
            const int32_t room = room_locked(b);
            // Closed: the USB stack is being torn down or brought up (see
            // setTxBlocked), or nobody is there.
            if (room < 0) return false;
            if (room >= need) {
                put_locked(b, message, length);
                s_host_deaf.store(false, std::memory_order_relaxed);
                g_usb_midi_tx_ok.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            const uint32_t taken = b.taken();
            stalled_ticks = waited && taken != taken_before ? 0 : stalled_ticks + 1;
            taken_before = taken;
        }
        if (stalled_ticks > 3) {
            s_host_deaf.store(true, std::memory_order_relaxed);
            break;
        }
        if (waited == kMaxWaitTicks) break;
        vTaskDelay(1);
    }
    g_usb_midi_tx_fail.fetch_add(1, std::memory_order_relaxed);
    return false;
}

size_t EspTinyUsbMidiTransport::room()
{
    const TxLock lock;
    const int32_t packets = room_locked(backend());
    return packets > 0 ? (size_t)packets : 0;
}

void EspTinyUsbMidiTransport::begin()
{
    if (initialized) {
        ESP_LOGI(TAG, "ESP TinyUSB MIDI transport already initialized");
        return;
    }

    ESP_LOGI(TAG, "Initializing ESP TinyUSB MIDI transport");

    // Initialize MIDI receive queue
    ESP_RETURN_VOID_ON_ERROR(initMidiQueue(), TAG, "Failed to initialize MIDI queue");

    // Check if TinyUSB is initialized and MIDI is available
    if (!tusb_inited()) {
        ESP_LOGE(TAG, "TinyUSB not initialized - cannot initialize MIDI transport");
        return;
    }

    initialized = true;
    usb_midi_connected = false;
    ESP_LOGI(TAG, "ESP TinyUSB MIDI transport initialized successfully");
}

void EspTinyUsbMidiTransport::end()
{
    if (!initialized) {
        return;
    }

    ESP_LOGI(TAG, "Ending ESP TinyUSB MIDI transport");

    // Deinitialize MIDI queue
    deinitMidiQueue();

    initialized = false;
    usb_midi_connected = false;
    ESP_LOGI(TAG, "ESP TinyUSB MIDI transport ended");
}

bool EspTinyUsbMidiTransport::available()
{
    if (!initialized || !queue_initialized || usb_midi_rx_queue == NULL) {
        ESP_LOGW(TAG, "ESP TinyUSB MIDI transport not available");
        return false;
    }

    return uxQueueMessagesWaiting(usb_midi_rx_queue) > 0;
}

uint8_t EspTinyUsbMidiTransport::read()
{
    if (!initialized || !queue_initialized || usb_midi_rx_queue == NULL) {
        ESP_LOGE(TAG, "ESP TinyUSB MIDI transport not initialized or queue not available");
        return 0;
    }

    uint8_t data = 0;
    if (xQueueReceive(usb_midi_rx_queue, &data, 0) == pdTRUE) {
        return data;
    }

    return 0;
}

void EspTinyUsbMidiTransport::flush()
{
    if (!initialized || !queue_initialized || usb_midi_rx_queue == NULL) {
        return;
    }

    // Clear the queue
    uint8_t dummy;
    while (xQueueReceive(usb_midi_rx_queue, &dummy, 0) == pdTRUE) {
        // Keep clearing until empty
    }
}

void EspTinyUsbMidiTransport::poll()
{
    if (!initialized) return;

    if (!queue_initialized || usb_midi_rx_queue == NULL) {
        ESP_LOGE(TAG, "ESP TinyUSB MIDI transport queue not initialized");
        return;
    }

    // Update connection status
    const Backend &b = backend();
    usb_midi_connected = b.mounted();

    if (!usb_midi_connected) {
        return;
    }

    // Poll for available MIDI data
    // Backpressure: a packet carries at most 3 data bytes. If the queue
    // can't take a whole packet, leave it in the TinyUSB FIFO — once the
    // FIFO fills the endpoint NAKs and the host retries, so a burst is
    // throttled instead of dropped. The parser drains the queue right
    // after poll() and the next iteration picks the FIFO back up.
    while (uxQueueSpacesAvailable(usb_midi_rx_queue) >= 3) {
        uint8_t packet[4];
        if (!b.packetRead(packet)) {
            break;
        }
        {
            // CIN (Code Index Number) determines how many data bytes are valid.
            // Using packet[i]!=0 is WRONG — 0x00 is a valid MIDI data byte.
            static const uint8_t cin_to_len[] = {
                0, 0, 2, 3,  // 0x0-0x3: reserved / cable / 2-byte / 3-byte system common
                3, 1, 2, 3,  // 0x4-0x7: SysEx start+cont(3) / SysEx end(1,2,3 bytes)
                3, 3, 3, 3,  // 0x8-0xB: NoteOff / NoteOn / PolyAT / CC
                2, 2, 3, 1,  // 0xC-0xF: ProgramChg / ChanPressure / PitchBend / SingleByte
            };
            uint8_t cin = packet[0] & 0x0F;
            uint8_t data_len = cin_to_len[cin];

            // Per-packet logging must stay off the INFO path: at MIDI-storm
            // rates the UART driver monopolizes CPU0 and trips the task
            // watchdog (IDLE0 starvation observed at ~100 pkt/s).
            ESP_LOGD(TAG, "Received USB MIDI packet: [%02X %02X %02X %02X] CIN=%X len=%d",
                     packet[0], packet[1], packet[2], packet[3], cin, data_len);

            // Overflow warn is time-limited: under sustained overload a
            // per-drop (or per-burst) warn still saturates the UART.
            static TickType_t last_overflow_warn = 0;
            for (int i = 1; i <= data_len; i++) {
                if (xQueueSend(usb_midi_rx_queue, &packet[i], 0) != pdTRUE) {
                    TickType_t now = xTaskGetTickCount();
                    if (now - last_overflow_warn >= pdMS_TO_TICKS(1000)) {
                        last_overflow_warn = now;
                        ESP_LOGW(TAG, "USB MIDI receive queue full, dropping data");
                    }
                    break;
                }
            }
        }
    }
}


END_MIDI_NAMESPACE


