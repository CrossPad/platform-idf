#include "usb_host_hid.h"

#include <atomic>
#include <cstring>

#include "CrosspadPlatform.hpp"
#include "crosspad/input/HidHostInput.hpp"
#include "crosspad/protocol/Stm32MessageHandler.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "tusb.h"

static const char *TAG = "usb_host_hid";

namespace {

namespace hid = crosspad::hid;

enum class Kind : uint8_t { None, Mouse, Keyboard };
enum class Ev : uint8_t { MouseReport, KeyReport, KeyAttach, KeyDetach, MouseDetach, AllDetach };

struct Item {
    Ev       ev;
    uint8_t  idx;
    uint16_t len;
    uint8_t  data[CFG_TUH_HID_EPIN_BUFSIZE];
};

constexpr UBaseType_t kQueueDepth = 24;

QueueHandle_t s_queue;
std::atomic<bool>     s_back{false};
std::atomic<uint32_t> s_dropped{0};

// The host task's alone: TinyUSB calls back from tuh_task().
Kind            s_kind[CFG_TUH_HID];
hid::MouseLayout s_layout[CFG_TUH_HID];   // read by the MIDI task only for a report queued after it was set
uint8_t         s_mice;

void post(Ev ev, uint8_t idx = 0, const uint8_t *data = nullptr, uint16_t len = 0)
{
    Item it{ev, idx, len, {}};
    if (len > sizeof it.data) len = it.len = sizeof it.data;
    if (len) std::memcpy(it.data, data, len);
    if (xQueueSend(s_queue, &it, 0) != pdTRUE) s_dropped.fetch_add(1, std::memory_order_relaxed);
}

void sink(const uint8_t *frame, unsigned len, void *)
{
    crosspad::getStm32MessageHandler().handleMessage(frame, len);
}

hid::HidHostInput s_input(sink, nullptr);

uint32_t now_ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

} // namespace

extern "C" void tuh_mount_cb(uint8_t dev)
{
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev, &vid, &pid);
    ESP_LOGI(TAG, "device %u mounted: %04x:%04x", dev, vid, pid);
}

extern "C" void tuh_umount_cb(uint8_t dev)
{
    ESP_LOGI(TAG, "device %u unmounted", dev);
}

extern "C" void tuh_hid_mount_cb(uint8_t dev, uint8_t idx, const uint8_t *desc, uint16_t len)
{
    if (idx >= CFG_TUH_HID) return;
    const uint8_t proto = tuh_hid_interface_protocol(dev, idx);
    s_kind[idx] = Kind::None;
    ESP_LOGI(TAG, "device %u: HID interface idx %u, protocol %u", dev, idx, proto);
    if (proto == HID_ITF_PROTOCOL_KEYBOARD) {
        s_kind[idx] = Kind::Keyboard;
        post(Ev::KeyAttach);
        ESP_LOGI(TAG, "keyboard mounted: idx %u", idx);
        // Boot protocol: 8-byte reports whatever the descriptor says. Read once it is set.
        if (!tuh_hid_set_protocol(dev, idx, HID_PROTOCOL_BOOT)) tuh_hid_receive_report(dev, idx);
        return;
    }
    hid::MouseLayout l;
    if (hid::parseMouse(desc, len, l)) {
        s_layout[idx] = l;
        s_kind[idx] = Kind::Mouse;
        s_mice++;
        ESP_LOGI(TAG, "mouse mounted: idx %u, report ID %u", idx, l.reportId);
        tuh_hid_receive_report(dev, idx);
        return;
    }
    if (proto == HID_ITF_PROTOCOL_MOUSE) {
        s_layout[idx] = hid::bootMouseLayout();
        s_kind[idx] = Kind::Mouse;
        s_mice++;
        ESP_LOGI(TAG, "mouse mounted: idx %u, boot protocol", idx);
        if (!tuh_hid_set_protocol(dev, idx, HID_PROTOCOL_BOOT)) tuh_hid_receive_report(dev, idx);
    }
}

extern "C" void tuh_hid_set_protocol_complete_cb(uint8_t dev, uint8_t idx, uint8_t)
{
    if (idx < CFG_TUH_HID && s_kind[idx] != Kind::None) tuh_hid_receive_report(dev, idx);
}

extern "C" void tuh_hid_report_received_cb(uint8_t dev, uint8_t idx, const uint8_t *report, uint16_t len)
{
    if (idx >= CFG_TUH_HID || s_kind[idx] == Kind::None) return;
    post(s_kind[idx] == Kind::Mouse ? Ev::MouseReport : Ev::KeyReport, idx, report, len);
    tuh_hid_receive_report(dev, idx);
}

extern "C" void tuh_hid_umount_cb(uint8_t, uint8_t idx)
{
    if (idx >= CFG_TUH_HID) return;
    const Kind k = s_kind[idx];
    s_kind[idx] = Kind::None;
    if (k == Kind::Keyboard) {
        ESP_LOGI(TAG, "keyboard unmounted: idx %u", idx);
        post(Ev::KeyDetach);
    } else if (k == Kind::Mouse && s_mice && --s_mice == 0) {
        ESP_LOGI(TAG, "mouse unmounted: idx %u", idx);
        post(Ev::MouseDetach);
    }
}

extern "C" void usb_host_hid_init(void)
{
    if (!s_queue) s_queue = xQueueCreate(kQueueDepth, sizeof(Item));
    else xQueueReset(s_queue);
    for (auto &k : s_kind) k = Kind::None;
    s_mice = 0;
    // Mice in the report protocol, so the wheel's field is where the descriptor says.
    tuh_hid_set_default_protocol(HID_PROTOCOL_REPORT);
}

extern "C" void usb_host_hid_deinit(void)
{
    if (s_queue) post(Ev::AllDetach);
}

extern "C" void usb_host_hid_poll(void)
{
    if (!s_queue) return;
    Item it;
    while (xQueueReceive(s_queue, &it, 0) == pdTRUE) {
        const uint32_t now = now_ms();
        switch (it.ev) {
        case Ev::MouseReport: s_input.mouseReport(s_layout[it.idx], it.data, it.len, now); break;
        case Ev::KeyReport:   s_input.keyboardReport(it.data, it.len, now); break;
        case Ev::KeyAttach:   s_input.keyboardAttach(now); break;
        case Ev::KeyDetach:   s_input.keyboardDetach(); break;
        case Ev::MouseDetach: s_input.mouseDetach(); break;
        case Ev::AllDetach:   s_input.keyboardDetach(); s_input.mouseDetach(); break;
        }
    }
    const uint32_t now = now_ms();
    s_input.loop(now);
    s_back.store(s_input.backHeld(now), std::memory_order_relaxed);
    const uint32_t dropped = s_dropped.exchange(0, std::memory_order_relaxed);
    if (dropped) ESP_LOGW(TAG, "%lu reports dropped: queue full", (unsigned long)dropped);
}

extern "C" bool usb_host_hid_back_held(void)
{
    return s_back.load(std::memory_order_relaxed);
}
