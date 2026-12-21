#include "crosspad/config/crosspad_config.h"

#if defined(USE_LVGL) && FEAT_USB_POWER_MONITOR

#include "settings_usb_power.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "bsp_worker.h"
#include "esp_attr.h"
#include "crosspad-gui/components/settings_ui.h"
#include "crosspad-gui/components/ui_toast.h"
#include "stm32_reg_map.h"
#include "usb_power.h"

/* The STM is read on the bsp_worker (an I2C transfer is not for the LVGL
 * thread) into a small ring; an lv_timer drains it into the chart. Both stop
 * with the page. */

namespace {

constexpr uint32_t kPoints = 120;               // chart width in samples
constexpr uint32_t kRing = 32;                  // worker -> LVGL, must outlast one timer period
constexpr uint32_t kTimerMs = 100;
constexpr int32_t kChartHeight = 100;
constexpr uint32_t kToastMs = 2000;
constexpr int kReadoutCells = 14;

enum Series : uint8_t { S_VBUS_STM, S_VBUS_ESP, S_VBAT, S_KEYS, S_ILM_STM, S_ILM_ESP, S_IBAT, S_COUNT };

struct SeriesInfo {
    const char * name;
    uint8_t color[3];
    lv_chart_axis_t axis;
};
const SeriesInfo kSeries[S_COUNT] = {
    { "VBUS STM", { 255, 200,   0 }, LV_CHART_AXIS_PRIMARY_Y },
    { "VBUS ESP", {   0, 200, 255 }, LV_CHART_AXIS_PRIMARY_Y },
    { "VBAT",     {   0, 220, 100 }, LV_CHART_AXIS_PRIMARY_Y },
    { "KEYS",     { 255, 120, 200 }, LV_CHART_AXIS_PRIMARY_Y },
    { "ILM STM",  { 255,  90,  60 }, LV_CHART_AXIS_SECONDARY_Y },
    { "ILM ESP",  { 170, 120, 255 }, LV_CHART_AXIS_SECONDARY_Y },
    { "IBAT",     { 230, 230, 230 }, LV_CHART_AXIS_SECONDARY_Y },
};

constexpr uint32_t bit(Series s) { return 1u << s; }
constexpr uint32_t kViewMask[] = {
    bit(S_VBUS_STM) | bit(S_VBUS_ESP) | bit(S_VBAT),   // Volts
    bit(S_ILM_STM) | bit(S_ILM_ESP),                   // OTG mA
    bit(S_KEYS),                                       // Keys
    bit(S_IBAT),                                       // Bat mA
    (1u << S_COUNT) - 1,                               // All
};
constexpr uint32_t kWindowMs[] = { 10000, 30000, 60000 };
const char kOtgPorts[] = "Off\nSTM port\nESP port";
const char kSources[] = "Auto\nESP only\nSTM only\nDual\nManual";   // index = CHG_SRC_*
const char * const kOtgStates[] = { "off", "starting", "on" };
const char * const kOtgReasons[] = { "none", "stopped", "unsupported", "port live", "other source",
                                     "eFuse fault", "boost fault", "no boost", "sleep" };
const char * const kSrcActive[] = { "none", "ESP", "STM", "both" };
const char * const kPortNames[] = { "off", "STM", "ESP" };

template <typename T, size_t N>
const char * pick(const T (&names)[N], unsigned i) { return i < N ? names[i] : "?"; }

// chosen on the page, kept for the next visit
uint8_t s_view;
uint8_t s_window = 1;
uint8_t s_otg;
uint8_t s_source;

EXT_RAM_BSS_ATTR usb_power_t s_ring[kRing];
std::atomic<uint32_t> s_head;
std::atomic<bool> s_failed;
uint32_t s_tail;

bsp_worker_job_t * s_job;
lv_timer_t * s_timer;
lv_obj_t * s_chart;
lv_obj_t * s_caption;
lv_obj_t * s_cell[kReadoutCells];
lv_chart_series_t * s_ser[S_COUNT];
usb_power_t s_last;

uint32_t period_ms() { return kWindowMs[s_window] / kPoints; }

uint32_t poll_job(void *) {
    usb_power_t p;
    if (usb_power_read(&p) != ESP_OK) {
        s_failed.store(true, std::memory_order_relaxed);
        return 0;
    }
    s_failed.store(false, std::memory_order_relaxed);
    const uint32_t h = s_head.load(std::memory_order_relaxed);
    s_ring[h % kRing] = p;
    s_head.store(h + 1, std::memory_order_release);
    return 0;
}

int32_t point(uint16_t v) { return v == USB_POWER_NA ? LV_CHART_POINT_NONE : v; }

void push_sample(const usb_power_t & p) {
    const int32_t v[S_COUNT] = {
        point(p.vbus_stm_mv), point(p.vbus_esp_mv), point(p.vbat_mv), point(p.keys_mv),
        point(p.ilm_stm_ma), point(p.ilm_esp_ma), static_cast<int32_t>(p.ibat_ma),
    };
    for (int i = 0; i < S_COUNT; i++) lv_chart_set_next_value(s_chart, s_ser[i], v[i]);
}

int32_t floor_to(int32_t v, int32_t step) { return (v >= 0 ? v / step : -((-v + step - 1) / step)) * step; }
int32_t ceil_to(int32_t v, int32_t step) { return -floor_to(-v, step); }

/* Fit one axis to what its visible series hold, in steps that keep the range
 * from twitching; returns false when nothing is plotted on it. */
bool fit_axis(lv_chart_axis_t axis, int32_t * lo, int32_t * hi) {
    int32_t mn = INT32_MAX, mx = INT32_MIN;
    for (int s = 0; s < S_COUNT; s++) {
        if (kSeries[s].axis != axis || !(kViewMask[s_view] & bit(static_cast<Series>(s)))) continue;
        const int32_t * y = lv_chart_get_series_y_array(s_chart, s_ser[s]);
        for (uint32_t i = 0; i < kPoints; i++) {
            if (y[i] == LV_CHART_POINT_NONE) continue;
            if (y[i] < mn) mn = y[i];
            if (y[i] > mx) mx = y[i];
        }
    }
    if (mn > mx) return false;
    const int32_t span = mx - mn;
    const int32_t step = span < 100 ? 10 : span < 1000 ? 100 : 500;
    *lo = floor_to(mn, step) - step;
    *hi = ceil_to(mx, step) + step;
    return true;
}

void set_text(lv_obj_t * label, const char * text) {
    if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

void fmt_value(char * out, size_t n, const char * name, int32_t v, const char * unit) {
    if (v == LV_CHART_POINT_NONE) snprintf(out, n, "%s  n/a", name);
    else snprintf(out, n, "%s  %ld %s", name, static_cast<long>(v), unit);
}

void update_readouts() {
    const usb_power_t & p = s_last;
    char t[40];
    const struct { Series s; int32_t v; const char * unit; } plotted[] = {
        { S_VBUS_STM, point(p.vbus_stm_mv), "mV" }, { S_VBUS_ESP, point(p.vbus_esp_mv), "mV" },
        { S_VBAT, point(p.vbat_mv), "mV" },         { S_KEYS, point(p.keys_mv), "mV" },
        { S_ILM_STM, point(p.ilm_stm_ma), "mA" },   { S_ILM_ESP, point(p.ilm_esp_ma), "mA" },
        { S_IBAT, p.ibat_ma, "mA" },
    };
    int c = 0;
    for (const auto & r : plotted) {
        fmt_value(t, sizeof t, kSeries[r.s].name, r.v, r.unit);
        set_text(s_cell[c++], t);
    }
    if (p.usb_flt_n == USB_POWER_NA) snprintf(t, sizeof t, "FLT  n/a");
    else snprintf(t, sizeof t, "FLT  %s  n=%u", (p.usb_flt & 1) ? "low" : "ok", static_cast<unsigned>(p.usb_flt_n));
    set_text(s_cell[c++], t);
    snprintf(t, sizeof t, "OTG  %s %s", pick(kPortNames, p.otg & 3), pick(kOtgStates, (p.otg >> 2) & 3));
    set_text(s_cell[c++], t);
    snprintf(t, sizeof t, "OTG end  %s", pick(kOtgReasons, p.otg >> 4));
    set_text(s_cell[c++], t);
    snprintf(t, sizeof t, "Source  %s", pick(kSrcActive, p.chg_src_act));
    set_text(s_cell[c++], t);
    fmt_value(t, sizeof t, "VINDPM", point(p.vindpm_mv), "mV");
    set_text(s_cell[c++], t);
    fmt_value(t, sizeof t, "IINLIM", point(p.iinlim_ma), "mA");
    set_text(s_cell[c++], t);
}

void update_caption() {
    char t[72];
    int n = snprintf(t, sizeof t, "%lu s", static_cast<unsigned long>(kWindowMs[s_window] / 1000));
    int32_t lo, hi;
    if (fit_axis(LV_CHART_AXIS_PRIMARY_Y, &lo, &hi)) {
        lv_chart_set_axis_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, lo, hi);
        n += snprintf(t + n, sizeof t - n, "   mV %ld..%ld", static_cast<long>(lo), static_cast<long>(hi));
    }
    if (fit_axis(LV_CHART_AXIS_SECONDARY_Y, &lo, &hi)) {
        lv_chart_set_axis_range(s_chart, LV_CHART_AXIS_SECONDARY_Y, lo, hi);
        snprintf(t + n, sizeof t - n, "   mA %ld..%ld", static_cast<long>(lo), static_cast<long>(hi));
    }
    set_text(s_caption, s_failed.load(std::memory_order_relaxed) ? "STM not answering" : t);
}

void timer_cb(lv_timer_t *) {
    const uint32_t head = s_head.load(std::memory_order_acquire);
    if (head - s_tail > kRing) s_tail = head - kRing;
    if (s_tail != head) {
        for (; s_tail != head; s_tail++) push_sample(s_ring[s_tail % kRing]);
        s_last = s_ring[(head - 1) % kRing];
        update_readouts();
    }
    update_caption();
    lv_chart_refresh(s_chart);
}

void apply_view() {
    for (int s = 0; s < S_COUNT; s++) {
        lv_chart_hide_series(s_chart, s_ser[s], !(kViewMask[s_view] & bit(static_cast<Series>(s))));
    }
    update_caption();
}

void view_cb(lv_event_t *) { apply_view(); }

void window_cb(lv_event_t *) {
    for (int s = 0; s < S_COUNT; s++) lv_chart_set_all_values(s_chart, s_ser[s], LV_CHART_POINT_NONE);
    if (s_job) bsp_worker_set_period(s_job, period_ms());
    update_caption();
}

void otg_cb(lv_event_t *) {
    if (usb_power_set_otg(s_otg) != ESP_OK) ui_toast_show("STM did not take the request", kToastMs, UI_TOAST_WARNING);
}

void source_cb(lv_event_t *) {
    if (usb_power_set_source(s_source) != ESP_OK) ui_toast_show("STM did not take the policy", kToastMs, UI_TOAST_WARNING);
}

void page_deleted_cb(lv_event_t *) {
    if (s_job) {
        bsp_worker_remove(s_job);
        s_job = nullptr;
    }
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = nullptr;
    }
    s_chart = nullptr;
    s_caption = nullptr;
}

lv_obj_t * build_chart(lv_obj_t * parent) {
    lv_obj_t * chart = lv_chart_create(parent);
    lv_obj_set_size(chart, LV_PCT(100), kChartHeight);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, kPoints);
    lv_chart_set_update_mode(chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(chart, 4, 0);
    lv_obj_set_style_bg_color(chart, lv_color_make(24, 24, 24), 0);
    lv_obj_set_style_bg_opa(chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chart, 0, 0);
    lv_obj_set_style_pad_all(chart, 4, 0);
    lv_obj_set_style_line_color(chart, lv_color_make(60, 60, 60), LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_size(chart, 0, 0, LV_PART_INDICATOR);
    for (int s = 0; s < S_COUNT; s++) {
        const uint8_t * c = kSeries[s].color;
        s_ser[s] = lv_chart_add_series(chart, lv_color_make(c[0], c[1], c[2]), kSeries[s].axis);
    }
    return chart;
}

lv_obj_t * build_readouts(lv_obj_t * parent) {
    lv_obj_t * box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_hor(box, 4, 0);
    for (int i = 0; i < kReadoutCells; i++) {
        s_cell[i] = lv_label_create(box);
        lv_obj_set_width(s_cell[i], LV_PCT(50));
        lv_label_set_long_mode(s_cell[i], LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(s_cell[i], &lv_font_montserrat_14, 0);
        lv_label_set_text(s_cell[i], "");
        const bool plotted = i < S_COUNT;
        const uint8_t * c = plotted ? kSeries[i].color : nullptr;
        lv_obj_set_style_text_color(s_cell[i], plotted ? lv_color_make(c[0], c[1], c[2]) : lv_color_white(), 0);
    }
    return box;
}

void cat_build_usb_power(lv_obj_t * parent, lv_group_t * group) {
    s_tail = s_head.load(std::memory_order_acquire);
    uint8_t v = 0;
    if (usb_power_get_otg(&v) == ESP_OK && v <= 2) s_otg = v;
    if (usb_power_get_source(&v) == ESP_OK && v <= CHG_SRC_MANUAL) s_source = v;

    lv_obj_t * root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_event_cb(root, page_deleted_cb, LV_EVENT_DELETE, nullptr);

    s_chart = build_chart(root);
    s_caption = lv_label_create(root);
    lv_obj_set_width(s_caption, LV_PCT(100));
    lv_obj_set_style_pad_hor(s_caption, 4, 0);
    lv_obj_set_style_text_font(s_caption, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_caption, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_caption, "");
    build_readouts(root);

    crosspad_gui::settings_section_header(root, "Chart");
    crosspad_gui::settings_row_dropdown(root, group, "View", "Volts\nOTG mA\nKeys\nBat mA\nAll", &s_view, view_cb);
    crosspad_gui::settings_row_dropdown(root, group, "Time base", "10 s\n30 s\n60 s", &s_window, window_cb);
    crosspad_gui::settings_section_header(root, "Power");
    crosspad_gui::settings_row_dropdown(root, group, "OTG out", kOtgPorts, &s_otg, otg_cb);
    crosspad_gui::settings_row_dropdown(root, group, "USB source", kSources, &s_source, source_cb);

    apply_view();
    s_job = bsp_worker_add("usb_power", period_ms(), poll_job, nullptr);
    if (!s_job) set_text(s_caption, "No worker job free");
    s_timer = lv_timer_create(timer_cb, kTimerMs, nullptr);
}

}  // namespace

void settings_usb_power_register(void) {
    static bool registered = false;
    uint8_t pcb = 0;
    if (registered || !usb_power_pcb_rev(&pcb) || pcb < USB_POWER_MIN_PCB) return;
    registered = true;
    crosspad_gui::SettingsCategory cat = { "USB power", LV_SYMBOL_CHARGE, cat_build_usb_power };
    crosspad_gui::settings_ui_add_category(cat);
}

#endif
