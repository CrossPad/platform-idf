/*
 * SPDX-FileCopyrightText: 2023-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Adapted from espressif__usb_device_uac for CrossPad composite device.
 * Always operates in AS_PART mode — TinyUSB lifecycle is managed externally.
 */

#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "tusb.h"
#include "uac_config.h"
#include "usb_device_uac.h"
#include "uac_descriptors.h"
#include "tusb_config_uac.h"

static const char *TAG = "usbd_uac";


#define N_SAMPLE_RATES  1

enum {
    VOLUME_CTRL_0_DB = 0,
    VOLUME_CTRL_10_DB = 2560,
    VOLUME_CTRL_20_DB = 5120,
    VOLUME_CTRL_30_DB = 7680,
    VOLUME_CTRL_40_DB = 10240,
    VOLUME_CTRL_50_DB = 12800,
    VOLUME_CTRL_60_DB = 15360,
    VOLUME_CTRL_70_DB = 17920,
    VOLUME_CTRL_80_DB = 20480,
    VOLUME_CTRL_90_DB = 23040,
    VOLUME_CTRL_100_DB = 25600,
    VOLUME_CTRL_SILENCE = 0x8000,
};

// Resolution per format
const uint8_t spk_resolutions_per_format[CFG_TUD_AUDIO_FUNC_1_N_FORMATS] = {CFG_TUD_AUDIO_FUNC_1_FORMAT_1_RESOLUTION_RX};
const uint8_t mic_resolutions_per_format[CFG_TUD_AUDIO_FUNC_1_N_FORMATS] = {CFG_TUD_AUDIO_FUNC_1_FORMAT_1_RESOLUTION_TX};

/* The speaker task takes the host's audio from TinyUSB's EP OUT FIFO in ~4 ms
 * chunks to keep its context switches down: tud_audio_rx_done_isr() wakes it
 * once a chunk has gathered, its own 4 ms timeout picks up the rest.
 * read_buf holds a chunk at the highest rate: 4ms @ 48kHz/2ch/16bit = 768 bytes */
#define SPK_TASK_READ_MS    4
#define SPK_TASK_READ_SZ    (DEFAULT_SAMPLE_RATE / 1000 * SPEAK_CHANNEL_NUM * 2 * SPK_TASK_READ_MS)

typedef struct {
    uac_device_config_t user_cfg;
    int8_t mute[CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX + 1];         // +1 for master channel 0
    int16_t volume[CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX + 1];      // +1 for master channel 0
    int16_t mic_buf1[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ / 2];
    int16_t mic_buf2[CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ / 2];
    int16_t *mic_buf_write;
    int16_t *mic_buf_read;
    int mic_data_size;
    int spk_itf_num;
    int mic_itf_num;
    uint8_t spk_resolution;
    uint8_t mic_resolution;
    uint32_t current_sample_rate;
    TaskHandle_t mic_task_handle;
    TaskHandle_t spk_task_handle;
    size_t spk_bytes_per_ms;
    size_t mic_bytes_per_interval;   /* exact for the interval: 44.1 kHz is 441 frames per 10 ms, not 44 per ms */
    uint32_t mic_frac;               /* carried thousandths of a frame, see usb_mic_task() */
    bool spk_active;
    bool mic_active;
} uac_device_t;

static uac_device_t *s_uac_device = NULL;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define UAC_ENTER_CRITICAL()        portENTER_CRITICAL(&s_mux)
#define UAC_EXIT_CRITICAL()         portEXIT_CRITICAL(&s_mux)
#define UAC_ENTER_CRITICAL_ISR()    portENTER_CRITICAL_ISR(&s_mux)
#define UAC_EXIT_CRITICAL_ISR()     portEXIT_CRITICAL_ISR(&s_mux)

/* What a control request reads of the device. The TinyUSB task answers from
 * this copy, taken inside s_mux: uac_device_deinit() clears s_uac_device under
 * the same lock before it frees the device, so a callback either has the
 * device for as long as it holds the lock or finds it gone (false: the
 * request is stalled). A channel the device does not have reads as 0. */
typedef struct {
    uint32_t sample_rate;
    int8_t mute;
    int16_t volume;
} uac_ctl_t;

static bool uac_ctl_read(uint8_t channel, uac_ctl_t *out)
{
    bool have = false;
    UAC_ENTER_CRITICAL();
    const uac_device_t *const dev = s_uac_device;
    if (dev) {
        const bool known = channel < TU_ARRAY_SIZE(dev->mute);
        out->sample_rate = dev->current_sample_rate;
        out->mute = known ? dev->mute[channel] : 0;
        out->volume = known ? dev->volume[channel] : 0;
        have = true;
    }
    UAC_EXIT_CRITICAL();
    return have;
}

// A UAC2 class-specific request, decoded from the standard setup packet:
// wValue = control selector (high) | channel (low), wIndex = entity (high) | interface (low).
typedef struct {
    tusb_control_request_t const *raw;
    uint8_t bRequest;
    uint8_t bChannelNumber;
    uint8_t bControlSelector;
    uint8_t bEntityID;
    uint16_t wLength;
} uac_request_t;

static uac_request_t uac_request_decode(tusb_control_request_t const *p_request)
{
    const uint16_t value = tu_le16toh(p_request->wValue);
    const uint16_t index = tu_le16toh(p_request->wIndex);
    return (uac_request_t) {
        .raw = p_request,
        .bRequest = p_request->bRequest,
        .bChannelNumber = TU_U16_LOW(value),
        .bControlSelector = TU_U16_HIGH(value),
        .bEntityID = TU_U16_HIGH(index),
        .wLength = tu_le16toh(p_request->wLength),
    };
}

// Helper for clock get requests
static bool uac_clock_get_request(uint8_t rhport, uac_request_t const *request, const uac_ctl_t *ctl)
{
    TU_ASSERT(request->bEntityID == UAC2_ENTITY_CLOCK);

    if (request->bControlSelector == AUDIO20_CS_CTRL_SAM_FREQ) {
        if (request->bRequest == AUDIO20_CS_REQ_CUR) {
            TU_LOG1("Clock get current freq %lu\r\n", ctl->sample_rate);
            audio20_control_cur_4_t curf = { (int32_t) tu_htole32(ctl->sample_rate) };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &curf, sizeof(curf));
        } else if (request->bRequest == AUDIO20_CS_REQ_RANGE) {
            audio20_control_range_4_n_t(N_SAMPLE_RATES) rangef = {
                .wNumSubRanges = tu_htole16(N_SAMPLE_RATES)
            };
            TU_LOG1("Clock get %d freq ranges\r\n", N_SAMPLE_RATES);
            rangef.subrange[0].bMin = (int32_t) ctl->sample_rate;
            rangef.subrange[0].bMax = (int32_t) ctl->sample_rate;
            rangef.subrange[0].bRes = 0;
            return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &rangef, sizeof(rangef));
        }
    } else if (request->bControlSelector == AUDIO20_CS_CTRL_CLK_VALID && request->bRequest == AUDIO20_CS_REQ_CUR) {
        audio20_control_cur_1_t cur_valid = { .bCur = 1 };
        return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &cur_valid, sizeof(cur_valid));
    }

    TU_LOG1("Clock get request not supported, entity = %u, selector = %u, request = %u\r\n",
            request->bEntityID, request->bControlSelector, request->bRequest);
    return false;
}

// Helper for clock set requests
static bool uac_clock_set_request(uint8_t rhport, uac_request_t const *request, uint8_t const *buf, const uac_ctl_t *ctl)
{
    (void)rhport;
    TU_ASSERT(request->bEntityID == UAC2_ENTITY_CLOCK);
    TU_VERIFY(request->bRequest == AUDIO20_CS_REQ_CUR);

    if (request->bControlSelector == AUDIO20_CS_CTRL_SAM_FREQ) {
        TU_VERIFY(request->wLength == sizeof(audio20_control_cur_4_t));
        uint32_t target_sample_rate = (uint32_t)((audio20_control_cur_4_t const *)buf)->bCur;
        TU_LOG1("Clock set current freq: %ld\r\n", target_sample_rate);
        if (target_sample_rate != ctl->sample_rate) {
            return false;
        }
        return true;
    }

    TU_LOG1("Clock set request not supported, entity = %u, selector = %u, request = %u\r\n",
            request->bEntityID, request->bControlSelector, request->bRequest);
    return false;
}

/* Feedback measured against a clock locked to the sample rate, not from the FIFO
 * level. AUDIO_FEEDBACK_METHOD_FIFO_COUNT regulates the OUT FIFO towards half
 * full; TinyUSB's own note calls out that it needs FIFO headroom to absorb its
 * jitter, and that headroom is what a small host buffer does not have. On macOS
 * a 2048-frame buffer played clean while 1024 glitched and 512 was unusable,
 * with zero USB errors in the kernel log throughout -- the packets were valid,
 * they carried the wrong sample count. Windows resamples over it.
 *
 * The method is declared FREQUENCY_FIXED only so TinyUSB enables the SOF
 * interrupt and calls tud_audio_feedback_interval_isr(); the value itself is
 * computed there. */
void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf, audio_feedback_params_t* feedback_param)
{
    (void)func_id;
    (void)alt_itf;
    uac_ctl_t ctl;
    feedback_param->method = AUDIO_FEEDBACK_METHOD_FREQUENCY_FIXED;
    feedback_param->sample_freq = uac_ctl_read(0, &ctl) ? ctl.sample_rate : DEFAULT_SAMPLE_RATE;
    feedback_param->frequency.mclk_freq = (uint32_t)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000UL;
}

/* Called from the SOF ISR every (1 << interval_shift) frames -- see
 * audiod_sof_isr(), which derives the shift from the feedback endpoint's
 * bInterval - 1. Full speed only, which is all this chip does.
 *
 * The value is computed here instead of through tud_audio_feedback_update():
 * that helper scales by 2^(16 - (frame_shift - 1)) while the callback covers
 * 2^frame_shift frames, which comes out one binary order high -- 96 samples per
 * frame instead of 48 at 48 kHz. Sending twice what the board consumes overruns
 * the OUT FIFO, measured as 30 % dropouts in a tone loopback.
 *
 * samples/frame = f_s * cycles / (f_cpu * n_frames), in 16.16. f_cpu is a valid
 * reference because it and the I2S sample clock both come from the same 40 MHz
 * crystal, so counting its cycles between host SOFs measures this board's rate
 * against the host's -- which is what the feedback endpoint reports. Requires
 * DFS to stay off (no CONFIG_PM_ENABLE); with frequency scaling the cycle count
 * would stop being proportional to time.
 *
 * Nothing else may go into this value -- no trim from the playback ring's
 * level. The host runs this device's OUT and IN streams on one clock, the one
 * the IN packets carry; a feedback that differs from it, even only while
 * refilling the ring after a stall, leaves the two streams that many frames
 * apart for good. macOS then reports "Streams wrapping on different frames"
 * on every buffer cycle and the playback stutters until the stream is
 * reopened (2026-10-18: a level PI loop here, any app start on the board). */
/* The last feedback value sent, samples per frame in 16.16, for UAC_STATS. */
static volatile uint32_t s_fb_q16;
/* Set when the speaker stream opens (macOS) or the host changes: the feedback counts from there. */
static volatile bool s_fb_restart;
/* The last SOF the feedback ISR saw (it runs every frame), for where in its
 * frame a speaker packet's interrupt came (uac_device_spk_timing). */
static volatile uint32_t s_sof_cycles;
static volatile uint32_t s_sof_frame;
/* The longest time between two SOF interrupts (us, reset on read) and the core they run on. */
static volatile uint32_t s_sof_gap_max_us;
static volatile uint32_t s_sof_core;
#define SOF_LATE_SLOTS 8
static struct { const char *name; uint32_t count; } s_sof_late[SOF_LATE_SLOTS];

int uac_device_sof_late(char *out, int len)
{
    int n = 0;
    for (int k = 0; k < SOF_LATE_SLOTS && s_sof_late[k].name && n < len; ++k)
        n += snprintf(out + n, len - n, "%s=%lu ", s_sof_late[k].name, (unsigned long)s_sof_late[k].count);
    return n;
}

/* Which host the feedback is shaped for (uac_device_set_host). The two want
 * opposite things from the same cycle count:
 *
 * Linux takes the last value it polled as it is, so one interval alone -- it
 * carries the SOF interrupt's own entry latency, a single one read +5800 ppm
 * in a test while the I2S ran at 44100.00 Hz -- made it play at 44079 Hz
 * and drain the ring into an underrun every 4-7 s. Over the last kFbWindow
 * calls the two ends carry one latency each and the error shrinks by the
 * window's length (2026-10-23).
 *
 * macOS, fed that steady value, began filling its own stream with silence
 * after 75-270 s -- 2-3 ms gaps every 12 ms that grew to the whole signal
 * (Out 2 on an external audio interface, UAC_FLOW zh, 6 runs of 3-5 min, 2026-10-24). Per interval
 * it played clean: the intervals telescope, their sum is exact, and macOS
 * averages them itself. */
static volatile uint8_t s_host = UAC_HOST_LINUX;

void uac_device_set_host(uac_host_t host)
{
    s_host = (uint8_t)host;
    s_fb_restart = true;
}

uac_host_t uac_device_get_host(void) { return (uac_host_t)s_host; }

TU_ATTR_FAST_FUNC void tud_audio_feedback_interval_isr(uint8_t func_id, uint32_t frame_number, uint8_t interval_shift)
{
    enum { kFbWindow = 128 };
    static uint32_t s_stamp[kFbWindow];
    static uint32_t s_count;
    static uint32_t s_prev_cycles;
    static bool s_have_prev;

    const uint32_t now = esp_cpu_get_cycle_count();
    {
        const uint32_t gap = (now - s_sof_cycles) / 240u;
        if (gap < 100000u && gap > s_sof_gap_max_us) s_sof_gap_max_us = gap;
        if (gap > 1300u && gap < 100000u) {
            /* Who held the core while this SOF waited: the task interrupted. */
            TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(esp_cpu_get_core_id());
            const char *n = t ? pcTaskGetName(t) : "?";
            int k;
            for (k = 0; k < SOF_LATE_SLOTS && s_sof_late[k].name && s_sof_late[k].name != n; ++k) {}
            if (k < SOF_LATE_SLOTS) { s_sof_late[k].name = n; s_sof_late[k].count++; }
        }
        s_sof_core = (uint32_t)esp_cpu_get_core_id();
    }
    s_sof_cycles = now;
    s_sof_frame = frame_number & 0x7FFu;
    /* A stream (re)opened or the host changed: the stamps are from before the gap. */
    if (s_fb_restart) {
        s_fb_restart = false;
        s_have_prev = false;
        s_count = 0;
    }

    uint32_t cycles, n_frames;
    if (s_host == UAC_HOST_LINUX) {
        const uint32_t slot = s_count % kFbWindow;
        const uint32_t then = s_stamp[slot];
        s_stamp[slot] = now;
        const uint32_t have = s_count < kFbWindow ? s_count : kFbWindow;
        s_count++;
        if (have == 0) return;
        /* Until the window fills, the oldest stamp is the first one. */
        cycles = now - (s_count <= kFbWindow ? s_stamp[0] : then);   /* unsigned wrap is intended */
        n_frames = have << interval_shift;
    } else {
        cycles = now - s_prev_cycles;   /* unsigned wrap is intended */
        s_prev_cycles = now;
        if (!s_have_prev) { s_have_prev = true; return; }
        n_frames = 1UL << interval_shift;
    }

    UAC_ENTER_CRITICAL_ISR();
    const uint32_t fs = s_uac_device ? s_uac_device->current_sample_rate : DEFAULT_SAMPLE_RATE;
    UAC_EXIT_CRITICAL_ISR();
    const uint32_t fcpu = (uint32_t)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000UL;

    uint64_t fb = (((uint64_t)fs * cycles) << 16) / ((uint64_t)fcpu * n_frames);

    /* FMT-2.0 section 2.3.1.1: the packet size must stay within one audio slot
     * of nominal, so a stale counter across a stream restart cannot run away. */
    const uint32_t nominal = (uint32_t)(((uint64_t)fs << 16) / 1000u);
    if (fb > (uint64_t)nominal + (1u << 16)) fb = (uint64_t)nominal + (1u << 16);
    if (fb < (uint64_t)nominal - (1u << 16)) fb = (uint64_t)nominal - (1u << 16);

    s_fb_q16 = (uint32_t)fb;
    tud_audio_n_fb_set(func_id, (uint32_t)fb);
}

uint32_t uac_device_feedback_q16(void) { return s_fb_q16; }

// Helper for feature unit get requests
static bool uac_feature_get_request(uint8_t rhport, uac_request_t const *request, const uac_ctl_t *ctl)
{
    TU_ASSERT(request->bEntityID == UAC2_ENTITY_SPK_FEATURE_UNIT ||
              request->bEntityID == UAC2_ENTITY_MIC_FEATURE_TERMINAL);

    if (request->bControlSelector == AUDIO20_FU_CTRL_MUTE && request->bRequest == AUDIO20_CS_REQ_CUR) {
        audio20_control_cur_1_t mute1 = { .bCur = ctl->mute };
        TU_LOG1("Get channel %u mute %d\r\n", request->bChannelNumber, mute1.bCur);
        return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &mute1, sizeof(mute1));
    } else if (UAC2_ENTITY_SPK_FEATURE_UNIT && request->bControlSelector == AUDIO20_FU_CTRL_VOLUME) {
        if (request->bRequest == AUDIO20_CS_REQ_RANGE) {
            audio20_control_range_2_n_t(1) range_vol = {
                .wNumSubRanges = tu_htole16(1),
                .subrange[0] = { .bMin = tu_htole16(-VOLUME_CTRL_50_DB), tu_htole16(VOLUME_CTRL_0_DB), tu_htole16(256) }
            };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &range_vol, sizeof(range_vol));
        } else if (request->bRequest == AUDIO20_CS_REQ_CUR) {
            audio20_control_cur_2_t cur_vol = { .bCur = tu_htole16(ctl->volume) };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &cur_vol, sizeof(cur_vol));
        }
    }
    TU_LOG1("Feature unit get request not supported, entity = %u, selector = %u, request = %u\r\n",
            request->bEntityID, request->bControlSelector, request->bRequest);
    return false;
}

static bool uac_feature_set_request(uint8_t rhport, uac_request_t const *request, uint8_t const *buf)
{
    (void)rhport;
    TU_ASSERT(request->bEntityID == UAC2_ENTITY_SPK_FEATURE_UNIT ||
              request->bEntityID == UAC2_ENTITY_MIC_FEATURE_TERMINAL);
    TU_VERIFY(request->bRequest == AUDIO20_CS_REQ_CUR);

    /* The value goes into the device inside s_mux; the user's callback is
     * copied out there and called after it, since it is not ours to run with
     * interrupts off. */
    const uint8_t channel = request->bChannelNumber;
    void *ctx = NULL;
    bool stored = false;

    if (request->bControlSelector == AUDIO20_FU_CTRL_MUTE) {
        TU_VERIFY(request->wLength == sizeof(audio20_control_cur_1_t));
        const int8_t mute = ((audio20_control_cur_1_t const *)buf)->bCur;
        uac_set_mute_cb_t cb = NULL;
        UAC_ENTER_CRITICAL();
        uac_device_t *const dev = s_uac_device;
        if (dev && channel < TU_ARRAY_SIZE(dev->mute)) {
            dev->mute[channel] = mute;
            cb = dev->user_cfg.set_mute_cb;
            ctx = dev->user_cfg.cb_ctx;
            stored = true;
        }
        UAC_EXIT_CRITICAL();
        TU_VERIFY(stored);
        TU_LOG1("Set speaker channel %d Mute: %d\r\n", channel, mute);
        if (cb) {
            cb(mute, ctx);
        }
        return true;
    } else if (request->bControlSelector == AUDIO20_FU_CTRL_VOLUME) {
        TU_VERIFY(request->wLength == sizeof(audio20_control_cur_2_t));
        const int16_t raw = ((audio20_control_cur_2_t const *)buf)->bCur;
        uac_set_volume_cb_t cb = NULL;
        UAC_ENTER_CRITICAL();
        uac_device_t *const dev = s_uac_device;
        if (dev && channel < TU_ARRAY_SIZE(dev->volume)) {
            dev->volume[channel] = raw;
            cb = dev->user_cfg.set_volume_cb;
            ctx = dev->user_cfg.cb_ctx;
            stored = true;
        }
        UAC_EXIT_CRITICAL();
        TU_VERIFY(stored);
        int volume_db = raw / 256;
        int volume = (volume_db + 50) * 2; // Map to range 0 to 100
        TU_LOG1("Set speaker channel %d volume: %d dB (%d)\r\n", channel, volume_db, volume);
        if (cb) {
            cb(volume, ctx);
        }
        return true;
    }

    TU_LOG1("Feature unit set request not supported, entity = %u, selector = %u, request = %u\r\n",
            request->bEntityID, request->bControlSelector, request->bRequest);
    return false;
}

//--------------------------------------------------------------------+
// Application Callback API Implementations
//--------------------------------------------------------------------+

bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    const uac_request_t req = uac_request_decode(p_request);
    uac_request_t const *request = &req;
    uac_ctl_t ctl;
    if (!uac_ctl_read(request->bChannelNumber, &ctl)) {
        return false;
    }

    if (request->bEntityID == UAC2_ENTITY_CLOCK) {
        return uac_clock_get_request(rhport, request, &ctl);
    }
    if (request->bEntityID == UAC2_ENTITY_SPK_FEATURE_UNIT) {
        return uac_feature_get_request(rhport, request, &ctl);
    }
    if (request->bEntityID == UAC2_ENTITY_MIC_FEATURE_TERMINAL) {
        return uac_feature_get_request(rhport, request, &ctl);
    }
    // Input terminal connector status (Windows asks "is mic connected?")
    if (request->bEntityID == UAC2_ENTITY_MIC_INPUT_TERMINAL ||
        request->bEntityID == UAC2_ENTITY_SPK_INPUT_TERMINAL) {
        if (request->bControlSelector == AUDIO20_TE_CTRL_CONNECTOR && request->bRequest == AUDIO20_CS_REQ_CUR) {
            audio20_control_cur_1_t cur_conn = { .bCur = 1 }; // connected
            return tud_audio_buffer_and_schedule_control_xfer(rhport, request->raw, &cur_conn, sizeof(cur_conn));
        }
    }

    TU_LOG1("Get request not handled, entity = %d, selector = %d, request = %d\r\n",
            request->bEntityID, request->bControlSelector, request->bRequest);
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *buf)
{
    const uac_request_t req = uac_request_decode(p_request);
    uac_request_t const *request = &req;
    uac_ctl_t ctl;
    if (!uac_ctl_read(request->bChannelNumber, &ctl)) {
        return false;
    }

    if (request->bEntityID == UAC2_ENTITY_SPK_FEATURE_UNIT ||
        request->bEntityID == UAC2_ENTITY_MIC_FEATURE_TERMINAL) {
        return uac_feature_set_request(rhport, request, buf);
    }
    if (request->bEntityID == UAC2_ENTITY_CLOCK) {
        return uac_clock_set_request(rhport, request, buf, &ctl);
    }

    TU_LOG1("Set request not handled, entity = %d, selector = %d, request = %d\r\n",
            request->bEntityID, request->bControlSelector, request->bRequest);
    return false;
}

bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;
    uint8_t const itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    uint8_t const alt = tu_u16_low(tu_le16toh(p_request->wValue));
    uac_input_open_cb_t open_cb = NULL;
    void *ctx = NULL;

    /* The device inside s_mux only (uac_ctl_read); the user's callback after it. */
    UAC_ENTER_CRITICAL();
    uac_device_t *const dev = s_uac_device;
    if (!dev) {
        UAC_EXIT_CRITICAL();
        return false;
    }
#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX
    if (dev->spk_itf_num == itf && alt == 0) {
        dev->spk_active = false;
    }
#endif
#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX
    if (dev->mic_itf_num == itf && alt == 0) {
        dev->mic_data_size = 0;
        dev->mic_active = false;
        open_cb = dev->user_cfg.input_open_cb;
        ctx = dev->user_cfg.cb_ctx;
    }
#endif
    UAC_EXIT_CRITICAL();

    if (open_cb) {
        open_cb(false, ctx);
    }
    return true;
}

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;
    uint8_t const itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    uint8_t const alt = tu_u16_low(tu_le16toh(p_request->wValue));
    bool spk_opened = false, mic_opened = false, no_task = false;
    uint32_t sample_rate = 0;
    uac_input_open_cb_t open_cb = NULL;
    void *ctx = NULL;

    TU_LOG2("Set interface %d alt %d\r\n", itf, alt);

    /* The device inside s_mux only (uac_ctl_read). The task is checked and
     * woken in the one section uac_device_deinit() takes its handle away in,
     * so the wake never reaches a task that is being deleted. Log lines and
     * the user's callback come after it. */
    UAC_ENTER_CRITICAL();
    uac_device_t *const dev = s_uac_device;
    if (!dev) {
        UAC_EXIT_CRITICAL();
        return false;
    }
    sample_rate = dev->current_sample_rate;

#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX
    if (dev->spk_itf_num == itf && alt != 0) {
        if (!dev->spk_task_handle) {
            no_task = true;
        } else {
            dev->spk_resolution = spk_resolutions_per_format[alt - 1];
            dev->spk_active = true;
            dev->spk_bytes_per_ms = sample_rate / 1000 * SPEAK_CHANNEL_NUM * dev->spk_resolution / 8;
            xTaskNotifyGive(dev->spk_task_handle);
            spk_opened = true;
        }
    }
#endif

#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX
    if (dev->mic_itf_num == itf && alt != 0) {
        if (!dev->mic_task_handle) {
            no_task = true;
        } else {
            dev->mic_data_size = 0;
            dev->mic_resolution = mic_resolutions_per_format[alt - 1];
            dev->mic_active = true;
            dev->mic_bytes_per_interval = sample_rate * MIC_INTERVAL_MS / 1000 * MIC_CHANNEL_NUM * dev->mic_resolution / 8;
            dev->mic_frac = 0;
            open_cb = dev->user_cfg.input_open_cb;
            ctx = dev->user_cfg.cb_ctx;
            xTaskNotifyGive(dev->mic_task_handle);
            mic_opened = true;
        }
    }
#endif
    UAC_EXIT_CRITICAL();

    if (no_task) {
        ESP_LOGE(TAG, "UAC task not running, cannot open interface %d-%d", itf, alt);
        return false;
    }
    if (spk_opened) {
        /* macOS: the nominal rate until tud_audio_feedback_interval_isr() has an
         * interval to measure. Linux keeps the window it was counting. */
        if (s_host == UAC_HOST_MACOS) {
            s_fb_restart = true;
            tud_audio_n_fb_set(0, (uint32_t)(((uint64_t)sample_rate << 16) / 1000u));
        }
        ESP_LOGI(TAG, "Speaker interface %d-%d opened", itf, alt);
    }
    if (mic_opened) {
        if (open_cb) {
            open_cb(true, ctx);
        }
        ESP_LOGI(TAG, "Microphone interface %d-%d opened", itf, alt);
    }

    return true;
}

/* The speaker stream as it arrives: packets, and packets short of the
 * rate's whole frames a millisecond (43 at 44.1 kHz). A host that sends
 * fewer frames does so in one of two ways -- fewer packets or shorter ones --
 * and a packet the board never armed for shows only as the first. */
static volatile uint32_t s_spk_packets;
static volatile uint32_t s_spk_short;
/* Frames with no speaker packet between two that came, two packets handled
 * in one frame, and the latest a packet's interrupt ran into its frame. */
static volatile uint32_t s_spk_skipped;
static volatile uint32_t s_spk_doubled;
static volatile uint32_t s_spk_late_us;
static uint32_t s_spk_last_frame = UINT32_MAX;

void uac_device_spk_packets(uint32_t *packets, uint32_t *short_packets)
{
    if (packets) *packets = s_spk_packets;
    if (short_packets) *short_packets = s_spk_short;
}

void uac_device_spk_timing(uint32_t *skipped, uint32_t *doubled, uint32_t *late_us)
{
    if (skipped) *skipped = s_spk_skipped;
    if (doubled) *doubled = s_spk_doubled;
    if (late_us) { *late_us = s_spk_late_us; s_spk_late_us = 0; }
}

void uac_device_sof_timing(uint32_t *gap_max_us, uint32_t *core)
{
    if (gap_max_us) { *gap_max_us = s_sof_gap_max_us; s_sof_gap_max_us = 0; }
    if (core) *core = s_sof_core;
}

/* DSTS of the S3's DWC2 (0x60080000 + 0x808): SOFFN, the current frame, in bits 8-18. */
static inline uint32_t spk_frame_now(void)
{
    return ((*(volatile uint32_t *)0x60080808u) >> 8) & 0x7FFu;
}

bool tud_audio_rx_done_isr(uint8_t rhport, uint16_t n_bytes_received, uint8_t func_id, uint8_t ep_out, uint8_t cur_alt_setting)
{
    (void)rhport;
    (void)func_id;
    (void)ep_out;
    (void)cur_alt_setting;

    /* uac_device_deinit() may run on the other core: the device and the task
     * handle are read, and the task woken, inside s_mux, which deinit takes to
     * remove the handle before it deletes the task and to clear s_uac_device
     * before it frees it. */
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    UAC_ENTER_CRITICAL_ISR();
    uac_device_t *const dev = s_uac_device;
    if (!dev) {
        UAC_EXIT_CRITICAL_ISR();
        return false;
    }
    TaskHandle_t const task = dev->spk_task_handle;
    const size_t chunk = dev->spk_bytes_per_ms * SPK_TASK_READ_MS;
    s_spk_packets++;
    if (n_bytes_received < dev->spk_bytes_per_ms) s_spk_short++;
    {
        const uint32_t fn = spk_frame_now();
        if (s_spk_last_frame != UINT32_MAX) {
            const uint32_t d = (fn - s_spk_last_frame) & 0x7FFu;
            if (d == 0) s_spk_doubled++;
            else if (d > 1 && d < 64) s_spk_skipped += d - 1;
        }
        s_spk_last_frame = fn;
        if (fn == s_sof_frame) {
            const uint32_t us = (esp_cpu_get_cycle_count() - s_sof_cycles) / 240u;
            if (us > s_spk_late_us) s_spk_late_us = us;
        }
    }

    /* Wake the speaker task once a read chunk (SPK_TASK_READ_MS of audio:
     * 704 B at 44.1 kHz stereo 16 bit) is in the FIFO, not for every 1 ms
     * packet -- each wake-up costs ~60-80 us for a 176 B copy. The task's
     * own SPK_TASK_READ_MS timeout collects what is short of a chunk. The
     * data waiting here changes nothing the host is told: the feedback is
     * measured in CPU cycles (tud_audio_feedback_interval_isr), not from
     * this FIFO's level. tud_audio_available() is a lock-free FIFO count. */
    if (n_bytes_received > 0 && task && tud_audio_available() >= chunk) {
        vTaskNotifyGiveFromISR(task, &xHigherPriorityTaskWoken);
    }
    UAC_EXIT_CRITICAL_ISR();
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    return true;
}

/* The capture stream as the host gets it: frames handed to TinyUSB, and
 * intervals the mic task replaced before the ISR had written them (lost). The
 * host clocks the speaker stream by this one, so a lost interval reads to it as
 * a slower board. */
static volatile uint32_t s_mic_sent_frames;
static volatile uint32_t s_mic_lost;

void uac_device_mic_flow(uint32_t *sent_frames, uint32_t *lost)
{
    if (sent_frames) *sent_frames = s_mic_sent_frames;
    if (lost) *lost = s_mic_lost;
}

bool tud_audio_tx_done_isr(uint8_t rhport, uint16_t n_bytes_sent, uint8_t func_id, uint8_t ep_in, uint8_t cur_alt_setting)
{
    (void)rhport;
    (void)n_bytes_sent;
    (void)func_id;
    (void)ep_in;
    (void)cur_alt_setting;

    /* The device is used inside s_mux only: uac_device_deinit() clears
     * s_uac_device under it before freeing the device. */
    UAC_ENTER_CRITICAL_ISR();
    uac_device_t *const dev = s_uac_device;
    if (!dev) {
        UAC_EXIT_CRITICAL_ISR();
        return false;
    }
    if (dev->mic_data_size > 0 && tu_fifo_remaining(tud_audio_get_ep_in_ff()) >= dev->mic_bytes_per_interval) {
        tud_audio_write((void *)dev->mic_buf_read, dev->mic_data_size);
        s_mic_sent_frames += dev->mic_data_size / (MIC_CHANNEL_NUM * dev->mic_resolution / 8);
        dev->mic_data_size = 0;
    }
    UAC_EXIT_CRITICAL_ISR();

    return true;
}

#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX
static volatile uint32_t s_spk_gap_max_us;
static volatile uint32_t s_spk_fifo_max;

void uac_device_spk_health(uint32_t *gap_max_us, uint32_t *fifo_max, uint32_t *fifo_size)
{
    if (gap_max_us) *gap_max_us = s_spk_gap_max_us;
    if (fifo_max) *fifo_max = s_spk_fifo_max;
    if (fifo_size) *fifo_size = CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ;
    s_spk_gap_max_us = 0;
    s_spk_fifo_max = 0;
}

/* Both tasks get the device as their argument, not from s_uac_device:
 * uac_device_deinit() deletes them before it frees it. */
static void usb_spk_task(void *pvParam)
{
    uac_device_t *const dev = pvParam;
    static uint8_t read_buf[SPK_TASK_READ_SZ];
    int64_t last_us = 0;

    while (1) {
        if (!dev->spk_active) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            last_us = 0;
            continue;
        }

        /* Woken by tud_audio_rx_done_isr() once a chunk is in the FIFO, or
         * after SPK_TASK_READ_MS to collect what is short of one. */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SPK_TASK_READ_MS));

        /* A gap well past the SPK_TASK_READ_MS timeout is this task kept off
         * the CPU: the host keeps sending, the FIFO fills and the ring drains. */
        const int64_t now_us = esp_timer_get_time();
        if (last_us && now_us - last_us > (int64_t)s_spk_gap_max_us) s_spk_gap_max_us = (uint32_t)(now_us - last_us);
        last_us = now_us;

        /* Up to a chunk at a time straight from TinyUSB's ep_out_ff, and
         * again while more is waiting: a pass that came late finds two chunks
         * there, and leaving the second for the next wake-up let the
         * consumer's ring run dry with the audio sitting in the FIFO. */
        for (int chunk = 0; chunk < 4; ++chunk) {
            int avail = tud_audio_available();
            if (chunk == 0 && avail > (int)s_spk_fifo_max) s_spk_fifo_max = (uint32_t)avail;
            if (avail <= 0) break;
            if (avail > (int)sizeof(read_buf)) avail = (int)sizeof(read_buf);
            /* Take only what the consumer can hold; the rest waits in the
             * FIFO for the next pass instead of being dropped. The host's rate
             * is not steered from here: the feedback endpoint reports the
             * board's clock counted in CPU cycles (tud_audio_feedback_interval_isr),
             * whatever the FIFO holds. */
            if (dev->user_cfg.output_space_cb) {
                size_t space = dev->user_cfg.output_space_cb(dev->user_cfg.cb_ctx);
                space -= space % (SPEAK_CHANNEL_NUM * 2);
                if ((size_t)avail > space) avail = (int)space;
                if (avail <= 0) break;
            }

            int nread = tud_audio_read(read_buf, avail);
            if (nread <= 0) break;
            if (dev->user_cfg.output_cb) {
                dev->user_cfg.output_cb(read_buf, nread, dev->user_cfg.cb_ctx);
            }
        }
    }
}
#endif

#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX
static void usb_mic_task(void *pvParam)
{
    uac_device_t *const dev = pvParam;
    TickType_t xLastWakeTime = xTaskGetTickCount();
    while (1) {
        if (dev->mic_active == false) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            xLastWakeTime = xTaskGetTickCount();
            continue;
        }
        /* Frames for this interval, carrying the remainder. This interval sets
         * both the task granularity and, through EP_IN_SW_BUF_SZ, the endpoint
         * buffer, so it is the knob for capture latency: the two together were
         * 21 ms of the offset a DAW records. Below 10 ms the frame count turns
         * fractional at 44.1 kHz (5 ms is 220.5) and truncating would run the
         * stream slow; carrying the thousandths keeps it exact. */
        const size_t frame_bytes = MIC_CHANNEL_NUM * dev->mic_resolution / 8;
        const uint32_t thousandths = dev->current_sample_rate * MIC_INTERVAL_MS;
        uint32_t frames = thousandths / 1000;
        dev->mic_frac += thousandths % 1000;
        if (dev->mic_frac >= 1000) {
            frames++;
            dev->mic_frac -= 1000;
        }
        size_t bytes_require = frames * frame_bytes;
        if (dev->user_cfg.input_cb) {
            size_t bytes_read = 0;
            esp_err_t ret = dev->user_cfg.input_cb((uint8_t *)dev->mic_buf_write, bytes_require, &bytes_read, dev->user_cfg.cb_ctx);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to read data from mic");
                continue;
            }
            int16_t *tmp_buf = dev->mic_buf_write;
            UAC_ENTER_CRITICAL();
            if (dev->mic_data_size > 0) s_mic_lost++;
            dev->mic_buf_write = dev->mic_buf_read;
            dev->mic_buf_read = tmp_buf;
            dev->mic_data_size = bytes_read;
            UAC_EXIT_CRITICAL();
        }

        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(MIC_INTERVAL_MS));
    }
}
#endif

esp_err_t uac_device_init(uac_device_config_t *config)
{
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "config is NULL");
    if (s_uac_device != NULL) {
        ESP_LOGW(TAG, "uac device already initialized");
        return ESP_OK;
    }

    /* TinyUSB is already installed and its callbacks arrive from the first
     * enumeration: the device is built here and shown to them only whole,
     * with both tasks in it (until then every request is stalled). */
    uac_device_t *const dev = calloc(1, sizeof(uac_device_t));
    ESP_RETURN_ON_FALSE(dev != NULL, ESP_ERR_NO_MEM, TAG, "Failed to allocate memory for uac device");

    dev->user_cfg.output_cb = config->output_cb;
    dev->user_cfg.input_cb = config->input_cb;
    dev->user_cfg.output_space_cb = config->output_space_cb;
    dev->user_cfg.cb_ctx = config->cb_ctx;
    dev->user_cfg.set_mute_cb = config->set_mute_cb;
    dev->user_cfg.set_volume_cb = config->set_volume_cb;
    dev->user_cfg.input_open_cb = config->input_open_cb;
    dev->current_sample_rate = (config->sample_rate && config->sample_rate <= DEFAULT_SAMPLE_RATE)
                                        ? config->sample_rate : DEFAULT_SAMPLE_RATE;
    dev->mic_buf_write = dev->mic_buf1;
    dev->mic_buf_read = dev->mic_buf2;

    // In AS_PART mode, interface numbers come from config
    dev->spk_itf_num = config->spk_itf_num;
    dev->mic_itf_num = config->mic_itf_num;

    // TinyUSB is managed externally — skip PHY and task init

    /* No intermediate StreamBuffer — spk_task reads directly from TinyUSB's
     * ep_out_ff FIFO via tud_audio_read(). */

    BaseType_t ret_val;

    /* Both tasks are copy loops between TinyUSB's FIFOs and the I2S bridge —
     * no flash access, no ISR context — so their stacks live in PSRAM. On a
     * board where BLE and the audio engine have already taken the internal
     * heap, two 4 kB internal stacks are exactly what makes entering USB audio
     * mode fail, and nothing here needs them to be internal. */
#define UAC_TASK_STACK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX
    ret_val = xTaskCreatePinnedToCoreWithCaps(usb_mic_task, "usb_mic_task", 4096, dev, CONFIG_UAC_MIC_TASK_PRIORITY,
                                      &dev->mic_task_handle, CONFIG_UAC_MIC_TASK_CORE == -1 ? tskNO_AFFINITY : CONFIG_UAC_MIC_TASK_CORE,
                                      UAC_TASK_STACK_CAPS);
    if (ret_val != pdPASS) {
        ESP_LOGE(TAG, "Failed to create usb_mic task");
        free(dev);
        return ESP_FAIL;
    }
#endif

#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX
    ret_val = xTaskCreatePinnedToCoreWithCaps(usb_spk_task, "usb_spk_task", 4096, dev, CONFIG_UAC_SPK_TASK_PRIORITY,
                                      &dev->spk_task_handle, CONFIG_UAC_SPK_TASK_CORE == -1 ? tskNO_AFFINITY : CONFIG_UAC_SPK_TASK_CORE,
                                      UAC_TASK_STACK_CAPS);
    if (ret_val != pdPASS) {
        ESP_LOGE(TAG, "Failed to create usb_spk task");
#if CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX
        vTaskDeleteWithCaps(dev->mic_task_handle);
#endif
        free(dev);
        return ESP_FAIL;
    }
#endif

    UAC_ENTER_CRITICAL();
    s_uac_device = dev;
    UAC_EXIT_CRITICAL();

    ESP_LOGI(TAG, "UAC Device initialized (AS_PART mode), sample rate: %"PRIu32" Hz, spk_itf: %d, mic_itf: %d",
             dev->current_sample_rate, dev->spk_itf_num, dev->mic_itf_num);
    return ESP_OK;
}

void uac_device_deinit(void)
{
    uac_device_t *const dev = s_uac_device;
    if (dev == NULL) {
        return;
    }

    /* The caller has stopped TinyUSB delivering first (usb_config_manager.cpp,
     * tinyusb_stop_delivery): its task is parked outside every callback. Its
     * interrupt may still be finishing on the other core, and every callback
     * takes s_mux for the device. The handles leave the device first, so
     * nothing wakes a task that is about to be deleted; the device stays in
     * place until both tasks are gone, because their loops read it. */
    UAC_ENTER_CRITICAL();
    TaskHandle_t const mic_task = dev->mic_task_handle;
    TaskHandle_t const spk_task = dev->spk_task_handle;
    dev->mic_task_handle = NULL;
    dev->spk_task_handle = NULL;
    UAC_EXIT_CRITICAL();

    if (mic_task) {
        vTaskDeleteWithCaps(mic_task);
    }
    if (spk_task) {
        vTaskDeleteWithCaps(spk_task);
    }

    UAC_ENTER_CRITICAL();
    s_uac_device = NULL;
    UAC_EXIT_CRITICAL();
    free(dev);
    ESP_LOGI(TAG, "UAC Device deinitialized");
}
