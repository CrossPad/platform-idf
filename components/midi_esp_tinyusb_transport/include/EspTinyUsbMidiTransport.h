#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_timer.h"
#include "esp_check.h"
#include "esp_log.h"
#include "midi_Namespace.h"
#include "EspTinyUsbMidiPlatform.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

BEGIN_MIDI_NAMESPACE

#define USB_MIDI_QUEUE_SIZE 512

class EspTinyUsbMidiTransport
{
public:
    EspTinyUsbMidiTransport();
    ~EspTinyUsbMidiTransport();

    // Arduino MIDI Transport interface
    void begin();
    void end();

    /**
     * @brief Send one message, whole or not at all, from any task.
     *
     * @p message is a channel message, or a SysEx frame with its F0 and F7.
     * All its packets go in side by side: no other task's message lands inside
     * it. Waits for room outside the lock, up to three ticks without the host
     * taking anything (a channel message not at all while the host is not
     * reading) and 20 in all; nobody waits behind a waiting message.
     * @return true when it is in the port's FIFO.
     */
    static bool send(const uint8_t *message, size_t length);
    /** Packets the port takes now, three SysEx bytes each; 0 while it is closed. */
    static size_t room();
    /** Bytes the other end has taken since boot, over changes of backend. */
    static uint32_t sentBytes();

    /* The MIDI library's way out, byte by byte, where two tasks' messages
     * mix, stays closed: everything goes through send(). */
    bool beginTransmission(uint8_t) { return false; }
    void endTransmission() {}
    void write(uint8_t) {}

    // Check if data is available (for receiving)
    bool available();

    // Read data from USB MIDI
    uint8_t read();

    // Flush any pending data
    void flush();

    // Poll for new MIDI data (should be called regularly)
    void poll();

    // Get the transport name
    const char* getName() const { return "ESP TinyUSB MIDI"; }

    // Thru functionality
    static bool thruActivated;

    /**
     * @brief Block/unblock USB MIDI transmission around a USB stack teardown.
     *
     * tud_midi_mounted() is not enough on its own: tud_deinit() runs the class
     * drivers' deinit — which destroys the MIDI endpoint-stream mutex — before
     * it clears _usbd_dev.cfg_num, so there is a window where the device still
     * reports itself mounted and a write asserts inside osal_mutex_lock on a
     * deleted semaphore. Anything that emits MIDI in that window (a pad hit
     * during a USB profile switch) takes the board down, so the switch closes
     * this gate for its duration instead.
     */
    static void setTxBlocked(bool blocked);
    static bool txBlocked();

    /**
     * @brief The USB stack the bytes go through.
     *
     * By default TinyUSB's device MIDI class, to the computer this board is
     * plugged into. The ESP port's host role installs its own, which carries
     * them to and from the device it hosts. Swap it only while sending is
     * blocked (setTxBlocked).
     */
    struct Backend {
        bool (*mounted)();
        /** One USB-MIDI event packet into @p packet, false when none waits. */
        bool (*packetRead)(uint8_t packet[4]);
        /** USB-MIDI event packets it takes now. */
        uint32_t (*room)();
        /** @p count packets, no more than room() said. */
        void (*packetWrite)(const uint8_t *packets, uint32_t count);
        /** Bytes the other end has taken, ever growing. */
        uint32_t (*taken)();
    };
    static void setBackend(const Backend &backend);
    /** Back to TinyUSB's device MIDI class, when the host role ends. */
    static void useDeviceBackend();

private:
    bool initialized;

    // Static members for shared queue
    static QueueHandle_t usb_midi_rx_queue;
    static bool queue_initialized;
    static bool usb_midi_connected;
    static volatile bool tx_blocked;

    // Initialize the shared MIDI receive queue
    static esp_err_t initMidiQueue();
    static void deinitMidiQueue();
};

END_MIDI_NAMESPACE

void periodic_midi_write_example_cb(void *arg);
void midi_task_read_example(void *arg);