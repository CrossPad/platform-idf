#include "usb_host_audio.h"
#include "usb_config_manager.h"
#include "usb_audio_bridge.h"
#include "usb_audio_port.h"
#include "IdfI2sInput.hpp"
#include "i2s_driver.h"
#include "audio/audio_task.h"
#include "esp_log.h"
#include "esp_private/usb_phy.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"
#include <atomic>

static const char *TAG = "usb_host_audio";

namespace {

constexpr uint32_t kFifoFrames = CFG_TUH_AUDIO_STREAM_BUFSIZE / (2 * sizeof(int16_t));
constexpr uint32_t kMountSettleMs = 100;
constexpr uint32_t kLogMs = 2000;

struct Stream {
    uint8_t idx = TUSB_INDEX_INVALID_8;
    uint8_t channels = 0;
    bool on = false;
};

usb_phy_handle_t s_phy;
std::atomic<bool> s_active{false};
bool s_test;

// Everything below is the host task's alone: TinyUSB calls back from tuh_task().
uint8_t s_dev = TUSB_INDEX_INVALID_8;
uint8_t s_pendingMount = TUSB_INDEX_INVALID_8;
TickType_t s_mountAt;
Stream s_in;    // device -> board (the device's capture stream)
Stream s_out;   // board -> device (its playback stream)
int16_t s_buf[kFifoFrames * 2];
uint32_t s_inFrames, s_outFrames, s_inPeak, s_outPeak, s_failEvents;

/* Loopback test pattern: frame n carries n in the left sample and a hash of
 * it in the right, so every frame checks itself and its place in the stream.
 * The hash of 0 is not 0: silence never passes for a frame. */
uint16_t s_txSeq;
struct Check {
    bool sync;
    uint16_t expect;
    uint32_t ok, corrupt, zero, jumps, lost, repeated;
    int32_t rttFrames;
} s_chk;

int16_t pattern_r(uint16_t l)
{
    return (int16_t)(uint16_t)((l * 40503u) ^ 0xA5C3u);
}

void check_frames(const int16_t *s, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t l = (uint16_t)s[2 * i];
        const int16_t r = s[2 * i + 1];
        if (l == 0 && r == 0) { s_chk.zero++; continue; }
        if (r != pattern_r(l)) { s_chk.corrupt++; continue; }
        if (s_chk.sync && l != s_chk.expect) {
            const int16_t d = (int16_t)(uint16_t)(l - s_chk.expect);
            s_chk.jumps++;
            if (d > 0) s_chk.lost += (uint32_t)d; else s_chk.repeated += (uint32_t)-d;
        } else if (s_chk.sync) {
            s_chk.ok++;
        }
        s_chk.sync = true;
        s_chk.expect = (uint16_t)(l + 1);
    }
    if (n) s_chk.rttFrames = (int16_t)(uint16_t)(s_txSeq - s_chk.expect);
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
        s_chk = Check{};
        usb_audio_input_open_cb(true, nullptr);
        s_out.on = tuh_audio_start(dev, s_out.idx);
        ESP_LOGI(TAG, "playback: stream %u, %u ch at %lu Hz, %s", s_out.idx, s_out.channels,
                 (unsigned long)rate, s_out.on ? "started" : "start failed");
    } else {
        ESP_LOGW(TAG, "playback: no 16-bit stream at %lu Hz", (unsigned long)rate);
    }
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
    if (s_test) {
        check_frames(s_buf, n);
        s_inFrames += n;
        return;
    }
    if (s_in.channels == 1) {
        for (uint32_t i = n; i-- > 0;) s_buf[2 * i] = s_buf[2 * i + 1] = s_buf[i];
    }
    const uint32_t p = peak(s_buf, n * 2);
    if (p > s_inPeak) s_inPeak = p;
    usb_audio_output_cb((uint8_t *)s_buf, n * 2 * sizeof(int16_t), nullptr);
    s_inFrames += n;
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
        s_outFrames += tuh_audio_write(s_dev, s_out.idx, s_buf, n);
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
    const uint32_t p = peak(s_buf, n * 2);
    if (p > s_outPeak) s_outPeak = p;
    if (s_out.channels == 1) {
        for (uint32_t i = 0; i < n; i++) s_buf[i] = (int16_t)(((int32_t)s_buf[2 * i] + s_buf[2 * i + 1]) / 2);
    }
    s_outFrames += tuh_audio_write(s_dev, s_out.idx, s_buf, n);
}

void host_task(void *)
{
    TickType_t lastLog = xTaskGetTickCount();
    for (;;) {
        tuh_task_ext(1, false);
        const TickType_t now = xTaskGetTickCount();
        if (s_pendingMount != TUSB_INDEX_INVALID_8 && now - s_mountAt >= pdMS_TO_TICKS(kMountSettleMs)) {
            const uint8_t dev = s_pendingMount;
            s_pendingMount = TUSB_INDEX_INVALID_8;
            configure(dev);
        }
        if (s_in.on) pump_in();
        if (s_out.on) pump_out();
        if (now - lastLog >= pdMS_TO_TICKS(kLogMs) && (s_in.on || s_out.on)) {
            const float secs = (float)(now - lastLog) / configTICK_RATE_HZ;
            if (s_test) {
                ESP_LOGI(TAG, "loopback: in %lu out %lu fr/s | ok %lu corrupt %lu zero %lu | jumps %lu lost %lu "
                         "repeated %lu | rtt %ld fr | fail %lu",
                         (unsigned long)(s_inFrames / secs), (unsigned long)(s_outFrames / secs),
                         (unsigned long)s_chk.ok, (unsigned long)s_chk.corrupt, (unsigned long)s_chk.zero,
                         (unsigned long)s_chk.jumps, (unsigned long)s_chk.lost, (unsigned long)s_chk.repeated,
                         (long)s_chk.rttFrames, (unsigned long)s_failEvents);
            } else {
                uint32_t pu = 0, pr = 0, cd = 0;
                size_t pl = 0, cl = 0;
                usb_audio_port_stats(&pu, &pr, &cd, &pl, &cl);
                ESP_LOGI(TAG, "in %lu fr/s peak %lu | out %lu fr/s peak %lu | play under %lu refused %lu level %u"
                         " | cap dropped %lu under %lu level %u | fail %lu",
                         (unsigned long)(s_inFrames / secs), (unsigned long)s_inPeak,
                         (unsigned long)(s_outFrames / secs), (unsigned long)s_outPeak,
                         (unsigned long)pu, (unsigned long)pr, (unsigned)pl,
                         (unsigned long)cd, (unsigned long)usb_audio_port_capture_underruns(), (unsigned)cl,
                         (unsigned long)s_failEvents);
            }
            lastLog = now;
            s_inFrames = s_outFrames = s_inPeak = s_outPeak = 0;
        }
    }
}

}  // namespace

extern "C" void tuh_audio_mount_cb(uint8_t idx)
{
    ESP_LOGI(TAG, "audio device mounted: idx %u addr %u", idx, tuh_audio_get_dev_addr(idx));
    s_pendingMount = idx;
    s_mountAt = xTaskGetTickCount();
}

extern "C" void tuh_audio_umount_cb(uint8_t idx)
{
    ESP_LOGI(TAG, "audio device unmounted: idx %u", idx);
    if (idx != s_dev) return;
    if (s_out.on) usb_audio_input_open_cb(false, nullptr);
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
        s_failEvents++;
        ESP_LOGW(TAG, "stream %u transfer failed: %u, restarting", stream_idx, result);
        tuh_audio_start(idx, stream_idx);
    } else if (result != XFER_RESULT_SUCCESS) {
        s_failEvents++;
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
    ESP_LOGW(TAG, "leaving the device role for the host role (a restart brings it back)");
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
        ESP_LOGE(TAG, "audio bridge: %s", esp_err_to_name(ret));
        return ret;
    }

    usb_phy_config_t phy = {};
    phy.controller = USB_PHY_CTRL_OTG;
    phy.target = USB_PHY_TARGET_INT;
    phy.otg_mode = USB_OTG_MODE_HOST;
    phy.otg_speed = USB_PHY_SPEED_UNDEFINED;
    ret = usb_new_phy(&phy, &s_phy);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "host PHY: %s", esp_err_to_name(ret));
        return ret;
    }
    const tusb_rhport_init_t init = {TUSB_ROLE_HOST, TUSB_SPEED_FULL};
    if (!tusb_rhport_init(0, &init)) {
        ESP_LOGE(TAG, "TinyUSB host init failed");
        return ESP_FAIL;
    }
    xTaskCreatePinnedToCore(host_task, "usbh_audio", 4096, nullptr, CONFIG_UAC_SPK_TASK_PRIORITY, nullptr, 1);
    ESP_LOGI(TAG, "host role up, waiting for an audio device");
    return ESP_OK;
}
