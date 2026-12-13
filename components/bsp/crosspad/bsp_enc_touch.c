#include "bsp_enc_touch.h"

#include "bsp_worker.h"
#include "crosspad_s3.h"
#include "esp_log.h"

static const char *TAG = "enc_touch";

#include "driver/touch_sens.h"

/* On the S3, touch channel N is GPIO N (1..14). */
#define ENC_TOUCH_CHAN            ((int)BSP_ENC_TOUCH_PIN)
/* Hysteresis, in permille of the untouched level: a touch starts when the
 * reading rises 25 % above it and ends when it falls back under 15 %. PCB 2.1
 * (CP0051): rest noise about 5 counts on 68000, a finger +88 %, a hand coming
 * close up to +12 % -- the start level takes the finger and not the approach,
 * and a finger that only grazes the knob, hovering about the start level, is
 * one touch and not one per crossing. The controller's own threshold sits at
 * the release level: it is what keeps the benchmark from following the finger. */
#define ENC_TOUCH_PRESS_PERMILLE   250
#define ENC_TOUCH_RELEASE_PERMILLE 150
#define ENC_TOUCH_SCAN_PERIOD_US   10000.0f
#define ENC_TOUCH_POLL_MS          10
#define ENC_TOUCH_CAL_SCANS        3

static touch_sensor_handle_t  s_sens;
static touch_channel_handle_t s_chan;
static bsp_worker_job_t      *s_job;
static uint32_t               s_press;
static uint32_t               s_release;
static volatile bool          s_active;
static volatile uint32_t      s_touches;

/* bsp_worker job: the touch state from the filtered reading, with hysteresis. */
static uint32_t poll(void *ctx)
{
    uint32_t bm = 0, sm = 0;
    if (touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &bm) != ESP_OK ||
        touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_SMOOTH, &sm) != ESP_OK) {
        return 0;
    }
    const uint32_t delta = sm > bm ? sm - bm : 0;
    if (!s_active && delta >= s_press) {
        s_active = true;
        s_touches++;
    } else if (s_active && delta < s_release) {
        s_active = false;
    }
    return 0;
}

static esp_err_t calibrate(void)
{
    esp_err_t err = touch_sensor_enable(s_sens);
    for (int i = 0; err == ESP_OK && i < ENC_TOUCH_CAL_SCANS; i++) {
        err = touch_sensor_trigger_oneshot_scanning(s_sens, 2000);
    }
    esp_err_t off = touch_sensor_disable(s_sens);
    if (err != ESP_OK) return err;
    if (off != ESP_OK) return off;

    uint32_t bm = 0;
    err = touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &bm);
    if (err != ESP_OK) return err;
    s_press   = bm * ENC_TOUCH_PRESS_PERMILLE / 1000;
    s_release = bm * ENC_TOUCH_RELEASE_PERMILLE / 1000;
    if (s_release == 0) s_release = 1;
    if (s_press <= s_release) s_press = s_release + 1;

    touch_channel_config_t chan_cfg = {
        .active_thresh    = {s_release},
        .charge_speed     = TOUCH_CHARGE_SPEED_7,
        .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
    };
    ESP_LOGI(TAG, "GPIO %d benchmark %lu, press %lu, release %lu", ENC_TOUCH_CHAN,
             (unsigned long)bm, (unsigned long)s_press, (unsigned long)s_release);
    return touch_sensor_reconfig_channel(s_chan, &chan_cfg);
}

esp_err_t bsp_enc_touch_start(uint8_t pcb_rev)
{
    if (!BSP_HAS_ENC_TOUCH || pcb_rev < BSP_ENC_TOUCH_MIN_PCB) return ESP_ERR_NOT_SUPPORTED;
    if (s_sens) return ESP_ERR_INVALID_STATE;

    touch_sensor_sample_config_t sample_cfg[] = {
        TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(500, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2),
    };
    touch_sensor_config_t sens_cfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, sample_cfg);
    sens_cfg.meas_interval_us = ENC_TOUCH_SCAN_PERIOD_US;

    /* A first guess; calibrate() replaces it with a share of the real benchmark. */
    touch_channel_config_t chan_cfg = {
        .active_thresh    = {2000},
        .charge_speed     = TOUCH_CHARGE_SPEED_7,
        .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
    };
    touch_sensor_filter_config_t filter_cfg = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();

    esp_err_t err = touch_sensor_new_controller(&sens_cfg, &s_sens);
    if (err == ESP_OK) err = touch_sensor_new_channel(s_sens, ENC_TOUCH_CHAN, &chan_cfg, &s_chan);
    if (err == ESP_OK) err = touch_sensor_config_filter(s_sens, &filter_cfg);
    if (err == ESP_OK) err = calibrate();
    if (err == ESP_OK) err = touch_sensor_enable(s_sens);
    if (err == ESP_OK) err = touch_sensor_start_continuous_scanning(s_sens);
    if (err == ESP_OK) {
        s_job = bsp_worker_add("enc_touch", ENC_TOUCH_POLL_MS, poll, NULL);
        if (!s_job) {
            err = ESP_ERR_NO_MEM;
            touch_sensor_stop_continuous_scanning(s_sens);
            touch_sensor_disable(s_sens);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
        if (s_chan) touch_sensor_del_channel(s_chan);
        if (s_sens) touch_sensor_del_controller(s_sens);
        s_chan = NULL;
        s_sens = NULL;
    }
    return err;
}

bool bsp_enc_touch_active(void)
{
    return s_sens && s_active;
}

void bsp_enc_touch_get_status(bsp_enc_touch_status_t *out)
{
    *out = (bsp_enc_touch_status_t){
        .started = s_sens != NULL,
        .active  = s_active,
        .touches = s_touches,
        .press   = s_press,
        .release = s_release,
    };
    if (!s_sens) return;
    touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &out->benchmark);
    touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_SMOOTH, &out->smooth);
}
