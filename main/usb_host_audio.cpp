#include "usb_host_audio.h"
#include "usb_host_midi.h"
#include "usb_host_hid.h"
#include "usb_config_manager.h"
#include "usb_audio_bridge.h"
#include "usb_audio_port.h"
#include "IdfI2sInput.hpp"
#include "i2s_driver.h"
#include "audio/audio_task.h"
#include "stm32_i2c.h"
#include "stm32_reg_map.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_private/usb_phy.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "tusb.h"
#include "host/hcd.h"
#include <atomic>

static const char *TAG = "usb_host_audio";

namespace {

constexpr uint32_t kFifoFrames = CFG_TUH_AUDIO_STREAM_BUFSIZE / (2 * sizeof(int16_t));
constexpr uint32_t kMountSettleMs = 100;
constexpr uint32_t kLogMs = 2000;
/* Above audio_rt (19) on the same core. An isochronous transfer is re-armed
 * from the host task after the last one completed; re-armed in a later frame
 * than the one it completed in, it misses a frame and that packet's audio is
 * gone. At 15, under the render, 4 more frames in 2000 carried no packet. */
constexpr UBaseType_t kTaskPriority = 20;

using Counter = std::atomic<uint32_t>;

struct Stream {
    uint8_t idx = TUSB_INDEX_INVALID_8;
    uint8_t channels = 0;
    bool on = false;
};

/* REG_PWR_ESP_PORT b7:5: the STM powers a sink on the ESP port and wants it hosted. */
constexpr uint8_t kStmPortHost = 4;

usb_phy_handle_t s_phy;
std::atomic<bool> s_active{false};
std::atomic<bool> s_streaming{false};
std::atomic<bool> s_stop{false};       // the host and log tasks end their loops
std::atomic<int> s_request{0};         // 1 start, -1 stop: carried out by usb_host_audio_poll()
SemaphoreHandle_t s_taskDone;          // given by each of the two tasks as it ends
TaskHandle_t s_logTask;
bool s_test;

// Everything below is the host task's alone: TinyUSB calls back from tuh_task().
uint8_t s_dev = TUSB_INDEX_INVALID_8;
uint8_t s_pendingMount = TUSB_INDEX_INVALID_8;
TickType_t s_mountAt;
Stream s_in;    // device -> board (the device's capture stream)
Stream s_out;   // board -> device (its playback stream)
uint32_t s_packetFrames;   // the most frames one playback packet takes
/* A copy buffer of the pump task, no DMA: PSRAM, internal RAM is the WiFi radio's. */
EXT_RAM_BSS_ATTR int16_t s_buf[kFifoFrames * 2];

/* Written by the host task, read by the log task. Totals, so that the reader
 * takes differences and resets nothing the writer owns; the peaks alone are
 * per log period, taken with exchange(0). */
struct Stats {
    Counter inFrames, outFrames, inPackets, outPackets, inEmpty, outEmpty, outSilent, fails;
    Counter inPeak, outPeak;
    Counter ok, corrupt, zero, jumps, lost, repeated;
    std::atomic<int32_t> rttFrames;
} s_st;

void add(Counter &c, uint32_t n)
{
    c.fetch_add(n, std::memory_order_relaxed);
}

void raise(Counter &c, uint32_t v)
{
    if (v > c.load(std::memory_order_relaxed)) c.store(v, std::memory_order_relaxed);
}

/* Loopback test pattern: frame n carries n in the left sample and a hash of
 * it in the right, so every frame checks itself and its place in the stream.
 * The hash of 0 is not 0: silence never passes for a frame. */
uint16_t s_txSeq;
bool s_rxSync;
uint16_t s_rxExpect;

int16_t pattern_r(uint16_t l)
{
    return (int16_t)(uint16_t)((l * 40503u) ^ 0xA5C3u);
}

void check_frames(const int16_t *s, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t l = (uint16_t)s[2 * i];
        const int16_t r = s[2 * i + 1];
        if (l == 0 && r == 0) { add(s_st.zero, 1); continue; }
        if (r != pattern_r(l)) { add(s_st.corrupt, 1); continue; }
        if (s_rxSync && l != s_rxExpect) {
            const int16_t d = (int16_t)(uint16_t)(l - s_rxExpect);
            add(s_st.jumps, 1);
            if (d > 0) add(s_st.lost, (uint32_t)d); else add(s_st.repeated, (uint32_t)-d);
        } else if (s_rxSync) {
            add(s_st.ok, 1);
        }
        s_rxSync = true;
        s_rxExpect = (uint16_t)(l + 1);
    }
    if (n) s_st.rttFrames.store((int16_t)(uint16_t)(s_txSeq - s_rxExpect), std::memory_order_relaxed);
}

uint32_t peak(const int16_t *s, uint32_t n)
{
    uint32_t p = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t a = (uint32_t)(s[i] < 0 ? -(int32_t)s[i] : s[i]);
        if (a > p) p = a;
    }
    return p;
}

/* The first 16-bit configuration of a stream in @p dir at @p rate, stereo
 * before mono; configures it and fills @p out. */
bool pick(uint8_t dev, tuh_audio_direction_t dir, uint32_t rate, Stream *out)
{
    for (uint8_t want = 2; want >= 1; want--) {
        for (uint8_t st = 0; st < tuh_audio_stream_count(dev); st++) {
            if (!tuh_audio_stream_exists(dev, st) || tuh_audio_stream_direction(dev, st) != dir) continue;
            for (uint8_t i = 0; i < tuh_audio_config_count(dev, st); i++) {
                tuh_audio_stream_config_t c;
                if (!tuh_audio_config_get(dev, st, i, &c) || c.format != TUH_AUDIO_FORMAT_S16_LE ||
                    c.sample_rate != rate || c.channels != want) {
                    continue;
                }
                if (!tuh_audio_configure(dev, st, i)) return false;
                out->idx = st;
                out->channels = want;
                return true;
            }
        }
    }
    return false;
}

void configure(uint8_t dev)
{
    const uint32_t rate = bsp_i2s_get_sample_rate();
    s_dev = dev;
    s_packetFrames = rate / 1000 + 1;
    if (pick(dev, TUH_AUDIO_STREAM_CAPTURE, rate, &s_in)) {
        s_in.on = tuh_audio_start(dev, s_in.idx);
        ESP_LOGI(TAG, "capture: stream %u, %u ch at %lu Hz, %s", s_in.idx, s_in.channels,
                 (unsigned long)rate, s_in.on ? "started" : "start failed");
    } else {
        ESP_LOGW(TAG, "capture: no 16-bit stream at %lu Hz", (unsigned long)rate);
    }
    if (pick(dev, TUH_AUDIO_STREAM_PLAYBACK, rate, &s_out)) {
        if (s_test && (s_out.channels != 2 || s_in.channels != 2)) {
            ESP_LOGE(TAG, "loopback test needs stereo both ways");
            return;
        }
        s_rxSync = false;
        usb_audio_input_open_cb(true, nullptr);
        s_out.on = tuh_audio_start(dev, s_out.idx);
        ESP_LOGI(TAG, "playback: stream %u, %u ch at %lu Hz, %s", s_out.idx, s_out.channels,
                 (unsigned long)rate, s_out.on ? "started" : "start failed");
    } else {
        ESP_LOGW(TAG, "playback: no 16-bit stream at %lu Hz", (unsigned long)rate);
    }
    s_streaming = s_in.on || s_out.on;
}

/* Device -> mixer: as much as brings the playback ring to half full, the same
 * rule the device role's speaker task follows; the rest waits in the FIFO. */
void pump_in()
{
    const uint32_t space = usb_audio_output_space_cb(nullptr) / (2 * sizeof(int16_t));
    uint32_t n = tuh_audio_read_available(s_dev, s_in.idx);
    if (n > space) n = space;
    if (n > kFifoFrames) n = kFifoFrames;
    if (n == 0) return;
    n = tuh_audio_read(s_dev, s_in.idx, s_buf, n);
    add(s_st.inFrames, n);
    if (s_test) {
        check_frames(s_buf, n);
        return;
    }
    if (s_in.channels == 1) {
        for (uint32_t i = n; i-- > 0;) s_buf[2 * i] = s_buf[2 * i + 1] = s_buf[i];
    }
    raise(s_st.inPeak, peak(s_buf, n * 2));
    usb_audio_output_cb((uint8_t *)s_buf, n * 2 * sizeof(int16_t), nullptr);
}

/* Mixer -> device: keeps the playback FIFO half full from the capture ring,
 * only with frames the ring already holds (a short read would re-prime it). */
void pump_out()
{
    const uint32_t space = tuh_audio_write_available(s_dev, s_out.idx);
    const uint32_t fill = kFifoFrames > space ? kFifoFrames - space : 0;
    if (fill >= kFifoFrames / 2) return;
    if (s_test) {
        const uint32_t n = kFifoFrames / 2 - fill;
        for (uint32_t i = 0; i < n; i++, s_txSeq++) {
            s_buf[2 * i] = (int16_t)s_txSeq;
            s_buf[2 * i + 1] = pattern_r(s_txSeq);
        }
        add(s_st.outFrames, tuh_audio_write(s_dev, s_out.idx, s_buf, n));
        return;
    }
    uint32_t pu = 0, pr = 0, cd = 0;
    size_t pl = 0, capLevel = 0;
    usb_audio_port_stats(&pu, &pr, &cd, &pl, &capLevel);
    uint32_t n = kFifoFrames / 2 - fill;
    if (n > capLevel) n = capLevel;
    if (n == 0) return;
    n = usb_audio_port_capture_read(s_buf, n);
    if (n == 0) return;
    raise(s_st.outPeak, peak(s_buf, n * 2));
    if (s_out.channels == 1) {
        for (uint32_t i = 0; i < n; i++) s_buf[i] = (int16_t)(((int32_t)s_buf[2 * i] + s_buf[2 * i + 1]) / 2);
    }
    add(s_st.outFrames, tuh_audio_write(s_dev, s_out.idx, s_buf, n));
}

/* The controller's interrupt is allocated on the core that initialises the
 * stack, so the host comes up here, on core 1. From core 0, where esp_timer
 * and the UART to the STM run, a playback packet went out a frame late twice
 * a second. */
void host_task(void *)
{
    usb_phy_config_t phy = {};
    phy.controller = USB_PHY_CTRL_OTG;
    phy.target = USB_PHY_TARGET_INT;
    phy.otg_mode = USB_OTG_MODE_HOST;
    phy.otg_speed = USB_PHY_SPEED_UNDEFINED;
    const esp_err_t ret = usb_new_phy(&phy, &s_phy);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "host PHY: %s", esp_err_to_name(ret));
        vTaskDelete(nullptr);
    }
    const tusb_rhport_init_t init = {TUSB_ROLE_HOST, TUSB_SPEED_FULL};
    if (!tusb_rhport_init(0, &init)) {
        ESP_LOGE(TAG, "TinyUSB host init failed");
        vTaskDelete(nullptr);
    }
    ESP_LOGI(TAG, "host role up, waiting for a device");
    while (!s_stop.load()) {
        tuh_task_ext(1, false);
        if (s_pendingMount != TUSB_INDEX_INVALID_8 &&
            xTaskGetTickCount() - s_mountAt >= pdMS_TO_TICKS(kMountSettleMs)) {
            const uint8_t dev = s_pendingMount;
            s_pendingMount = TUSB_INDEX_INVALID_8;
            configure(dev);
        }
        if (s_in.on) pump_in();
        if (s_out.on) pump_out();
        usb_host_midi_pump();
    }
    // The device, if any, is unmounted on the way (its callbacks run here), then the controller and the PHY go.
    tusb_deinit(0);
    usb_del_phy(s_phy);
    s_phy = nullptr;
    xSemaphoreGive(s_taskDone);
    vTaskDelete(nullptr);
}

/* The statistics, every kLogMs, from a task of their own: a log line takes
 * tens of milliseconds on the UART, and in the host task every one of them
 * was a frame without a packet. */
void log_task(void *)
{
    uint32_t prevFrame = hcd_frame_number(0);
    uint32_t pIn = 0, pOut = 0, pInPk = 0, pOutPk = 0, pInEmpty = 0, pOutEmpty = 0, pSilent = 0;
    for (;;) {
        // Woken early by usb_host_audio_stop(): it ends before the controller does.
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kLogMs));
        if (s_stop.load()) break;
        const uint32_t frame = hcd_frame_number(0);
        const uint32_t frames = (frame - prevFrame) & 0x3FFFu;   // the controller counts 14 bits
        prevFrame = frame;
        const uint32_t in = s_st.inFrames.load(), out = s_st.outFrames.load();
        const uint32_t inPk = s_st.inPackets.load(), outPk = s_st.outPackets.load();
        const uint32_t inEmpty = s_st.inEmpty.load(), outEmpty = s_st.outEmpty.load();
        const uint32_t silent = s_st.outSilent.load();
        if (!s_streaming) {
            pIn = in, pOut = out, pInPk = inPk, pOutPk = outPk, pInEmpty = inEmpty, pOutEmpty = outEmpty;
            pSilent = silent;
            continue;
        }
        const float secs = frames / 1000.0f;
        if (s_test) {
            ESP_LOGI(TAG, "loopback: in %lu out %lu fr/s | ok %lu corrupt %lu zero %lu | jumps %lu lost %lu "
                     "repeated %lu | rtt %ld fr",
                     (unsigned long)((in - pIn) / secs), (unsigned long)((out - pOut) / secs),
                     (unsigned long)s_st.ok.load(), (unsigned long)s_st.corrupt.load(),
                     (unsigned long)s_st.zero.load(), (unsigned long)s_st.jumps.load(),
                     (unsigned long)s_st.lost.load(), (unsigned long)s_st.repeated.load(),
                     (long)s_st.rttFrames.load());
        } else {
            uint32_t pu = 0, pr = 0, cd = 0;
            size_t pl = 0, cl = 0;
            usb_audio_port_stats(&pu, &pr, &cd, &pl, &cl);
            ESP_LOGI(TAG, "in %lu fr/s peak %lu | out %lu fr/s peak %lu | play under %lu refused %lu level %u"
                     " | cap dropped %lu under %lu level %u",
                     (unsigned long)((in - pIn) / secs), (unsigned long)s_st.inPeak.exchange(0),
                     (unsigned long)((out - pOut) / secs), (unsigned long)s_st.outPeak.exchange(0),
                     (unsigned long)pu, (unsigned long)pr, (unsigned)pl,
                     (unsigned long)cd, (unsigned long)usb_audio_port_capture_underruns(), (unsigned)cl);
        }
        uint32_t midiIn = 0, midiOut = 0, midiDropped = 0;
        usb_host_midi_counts(&midiIn, &midiOut, &midiDropped);
        ESP_LOGI(TAG, "usb: %lu frames | packets in %lu out %lu | empty in %lu out %lu | silent out %lu | fail %lu"
                 " | midi in %lu out %lu dropped %lu",
                 (unsigned long)frames, (unsigned long)(inPk - pInPk), (unsigned long)(outPk - pOutPk),
                 (unsigned long)(inEmpty - pInEmpty), (unsigned long)(outEmpty - pOutEmpty),
                 (unsigned long)(silent - pSilent), (unsigned long)s_st.fails.load(),
                 (unsigned long)midiIn, (unsigned long)midiOut, (unsigned long)midiDropped);
        pIn = in, pOut = out, pInPk = inPk, pOutPk = outPk, pInEmpty = inEmpty, pOutEmpty = outEmpty;
        pSilent = silent;
    }
    xSemaphoreGive(s_taskDone);
    vTaskDelete(nullptr);
}

}  // namespace

extern "C" void tuh_audio_mount_cb(uint8_t idx)
{
    ESP_LOGI(TAG, "audio device mounted: idx %u addr %u", idx, tuh_audio_get_dev_addr(idx));
    s_pendingMount = idx;
    s_mountAt = xTaskGetTickCount();
}

extern "C" void tuh_audio_capture_cb(uint8_t, uint8_t, uint16_t xferred_bytes)
{
    add(s_st.inPackets, 1);
    if (xferred_bytes == 0) add(s_st.inEmpty, 1);
}

/* Called before the next packet is taken from the FIFO: with less than a
 * packet in it, that packet goes out as silence. */
extern "C" void tuh_audio_playback_cb(uint8_t idx, uint8_t stream_idx, uint16_t xferred_bytes)
{
    add(s_st.outPackets, 1);
    if (xferred_bytes == 0) add(s_st.outEmpty, 1);
    if (kFifoFrames - tuh_audio_write_available(idx, stream_idx) < s_packetFrames) add(s_st.outSilent, 1);
}

extern "C" void tuh_audio_umount_cb(uint8_t idx)
{
    ESP_LOGI(TAG, "audio device unmounted: idx %u", idx);
    if (idx != s_dev) return;
    if (s_out.on) usb_audio_input_open_cb(false, nullptr);
    s_streaming = false;
    s_dev = TUSB_INDEX_INVALID_8;
    s_pendingMount = TUSB_INDEX_INVALID_8;
    s_in = Stream{};
    s_out = Stream{};
}

extern "C" void tuh_audio_event_cb(uint8_t idx, uint8_t stream_idx, tuh_audio_event_t event,
                                   tusb_xfer_result_t result)
{
    if (event != TUH_AUDIO_EVENT_START_COMPLETE && event != TUH_AUDIO_EVENT_STOP_COMPLETE) {
        // A failed transfer stops the stream; it is configured still, so starting it resumes it.
        add(s_st.fails, 1);
        ESP_LOGW(TAG, "stream %u transfer failed: %u, restarting", stream_idx, result);
        tuh_audio_start(idx, stream_idx);
    } else if (result != XFER_RESULT_SUCCESS) {
        add(s_st.fails, 1);
        ESP_LOGW(TAG, "stream %u %s failed: %u", stream_idx,
                 event == TUH_AUDIO_EVENT_START_COMPLETE ? "start" : "stop", result);
    }
}

extern "C" bool usb_host_audio_active(void)
{
    return s_active.load();
}

extern "C" esp_err_t usb_host_audio_start(bool loopback_test)
{
    if (s_active.exchange(true)) return ESP_OK;
    s_test = loopback_test;
    ESP_LOGW(TAG, "leaving the device role for the host role");
    esp_err_t ret = usb_config_manager_release_port();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "releasing the device stack: %s", esp_err_to_name(ret));
        s_active = false;
        return ret;
    }

    // The capture tap becomes the only RX reader, as in the device's audio profile.
    crosspad::IdfI2sInput::setSuppressed(true);
    ret = usb_audio_bridge_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "audio bridge: %s; back to the device role", esp_err_to_name(ret));
        crosspad::IdfI2sInput::setSuppressed(false);
        usb_config_manager_reclaim_port();
        s_active = false;
        return ret;
    }

    if (!s_taskDone) s_taskDone = xSemaphoreCreateCounting(2, 0);
    s_stop = false;
    usb_host_midi_init();
    usb_host_hid_init();
    xTaskCreatePinnedToCore(host_task, "usbh_audio", 4096, nullptr, kTaskPriority, nullptr, 1);
    xTaskCreate(log_task, "usbh_log", 3072, nullptr, 1, &s_logTask);
    return ESP_OK;
}

extern "C" esp_err_t usb_host_audio_stop(void)
{
    if (!s_active.load()) return ESP_OK;
    ESP_LOGW(TAG, "leaving the host role for the device role");
    s_stop = true;
    xTaskNotifyGive(s_logTask);
    for (int i = 0; i < 2; i++) xSemaphoreTake(s_taskDone, portMAX_DELAY);
    usb_host_midi_deinit();
    usb_host_hid_deinit();
    usb_audio_bridge_deinit();
    crosspad::IdfI2sInput::setSuppressed(false);
    const esp_err_t ret = usb_config_manager_reclaim_port();
    if (ret != ESP_OK) ESP_LOGE(TAG, "device stack back: %s", esp_err_to_name(ret));
    s_active = false;
    return ret;
}

extern "C" void usb_host_audio_request(bool host)
{
    s_request.store(host ? 1 : -1);
}

extern "C" void usb_host_audio_poll(void)
{
    // A start waits for the audio engine: the bridge needs both I2S interfaces (at boot the
    // STM's register is read before they are up). Asked again on the next pass.
    if (s_request.load() > 0) {
        for (int i = 0; i < BSP_I2S_INTERFACE_MAX; i++) {
            if (!bsp_i2s_get_tx_handle((bsp_i2s_interface_t)i) || !bsp_i2s_get_rx_handle((bsp_i2s_interface_t)i)) return;
        }
    }
    const int r = s_request.exchange(0);
    if (r > 0) usb_host_audio_start(false);
    else if (r < 0) usb_host_audio_stop();
}

extern "C" void usb_host_audio_sync(void)
{
    uint8_t v = 0;
    if (stm32_i2c_read_u8(REG_PWR_ESP_PORT, &v) == ESP_OK && (v >> 5) == kStmPortHost) {
        ESP_LOGI(TAG, "the STM powers a device on the ESP port: hosting it");
        usb_host_audio_request(true);
    }
}
