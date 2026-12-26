#include "fake_net.hpp"

#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <stdexcept>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "net_host.h"
#include "wifi_creds.h"
#include "crosspad/status/CrosspadStatus.hpp"

esp_event_base_t const WIFI_EVENT = "WIFI_EVENT";
esp_event_base_t const IP_EVENT = "IP_EVENT";

struct FakeQueue {
    size_t itemSize, length;
    std::deque<std::vector<uint8_t>> items;
};
struct FakeTimer {
    esp_timer_cb_t cb;
    void* arg;
    bool active;
    uint64_t dueUs, periodUs;
};

namespace {
/* The two ways the control task leaves its endless loop on one thread: blocked
 * on an empty queue, and deleted. Its state is in statics, so entering it again
 * from the top is the same as resuming it. */
struct TaskBlocked {};
struct TaskDeleted {};

TaskFunction_t s_fn;
void* s_arg;
bool s_inTask;
FakeQueue* s_queue;
std::vector<std::unique_ptr<FakeTimer>> s_timers;
std::unique_ptr<FakeEventGroup> s_group;
uint64_t s_nowUs = 1000000;
bool s_started, s_inited, s_connecting, s_associated;
esp_netif_t s_netif;
uint32_t s_heldIp;
wifi_config_t s_config;

struct Handler {
    esp_event_base_t base;
    int32_t id;
    esp_event_handler_t fn;
    void* arg;
};
std::vector<Handler> s_handlers;

void dispatch(esp_event_base_t base, int32_t id, void* data) {
    for (const Handler& h : s_handlers)
        if (h.base == base && (h.id == ESP_EVENT_ANY_ID || h.id == id)) h.fn(h.arg, base, id, data);
}

void note(const char* what) { fake_net::calls.emplace_back(what); }
}  // namespace

namespace fake_net {

std::vector<std::string> calls;
crosspad::WifiNetworkList saved;
int credWrites;
std::vector<std::string> puts;
int bleHeld, bleReleased;

int count(const std::string& call) { return static_cast<int>(std::count(calls.begin(), calls.end(), call)); }
bool taskAlive() { return s_fn != nullptr; }
bool radioOn() { return s_started; }
bool driverInited() { return s_inited; }
size_t queued() { return s_queue ? s_queue->items.size() : 0; }
uint64_t nowMs() { return s_nowUs / 1000; }

void pump() {
    if (!s_fn || s_inTask) return;
    s_inTask = true;
    try {
        s_fn(s_arg);
    } catch (const TaskBlocked&) {
    } catch (const TaskDeleted&) {
        s_fn = nullptr;
    }
    s_inTask = false;
}

void advance(uint64_t ms) {
    const uint64_t end = s_nowUs + ms * 1000;
    pump();
    for (;;) {
        FakeTimer* next = nullptr;
        for (auto& t : s_timers)
            if (t && t->active && t->dueUs <= end && (!next || t->dueUs < next->dueUs)) next = t.get();
        if (!next) break;
        s_nowUs = std::max(s_nowUs, next->dueUs);
        if (next->periodUs) next->dueUs += next->periodUs;
        else next->active = false;
        next->cb(next->arg);
        pump();
    }
    s_nowUs = end;
}

void driverGotIp(uint32_t ip) {
    s_heldIp = ip;
    s_connecting = false;
    s_associated = true;
    ip_event_got_ip_t e{};
    e.ip_info.ip.addr = ip;
    dispatch(IP_EVENT, IP_EVENT_STA_GOT_IP, &e);
}

void driverDisconnected(uint8_t reason) {
    s_heldIp = 0;
    s_connecting = false;
    s_associated = false;
    wifi_event_sta_disconnected_t e{reason};
    dispatch(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &e);
}

std::string connectingTo() {
    const char* s = reinterpret_cast<const char*>(s_config.sta.ssid);
    return std::string(s, strnlen(s, sizeof s_config.sta.ssid));
}

}  // namespace fake_net

// ── tasks ──
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char*, uint32_t, void* arg, UBaseType_t,
                                   TaskHandle_t* out, BaseType_t) {
    if (s_fn) throw std::logic_error("a second control task");
    note("task_create");
    s_fn = fn;
    s_arg = arg;
    if (out) *out = &s_fn;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t) {
    note("task_delete");
    throw TaskDeleted{};
}
void vTaskDelay(TickType_t ticks) { s_nowUs += static_cast<uint64_t>(ticks) * 1000; }
TickType_t xTaskGetTickCount() { return static_cast<TickType_t>(s_nowUs / 1000); }

// ── queue ──
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t itemSize) {
    s_queue = new FakeQueue{itemSize, length, {}};
    return s_queue;
}
void vQueueDelete(QueueHandle_t q) {
    if (q == s_queue) s_queue = nullptr;
    delete q;
}
BaseType_t xQueueSend(QueueHandle_t q, const void* item, TickType_t) {
    if (q->items.size() >= q->length) return pdFALSE;
    const auto* p = static_cast<const uint8_t*>(item);
    q->items.emplace_back(p, p + q->itemSize);
    return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t q, void* item, TickType_t wait) {
    if (q->items.empty()) {
        if (wait == portMAX_DELAY) throw TaskBlocked{};
        return pdFALSE;
    }
    std::memcpy(item, q->items.front().data(), q->itemSize);
    q->items.pop_front();
    return pdTRUE;
}

// ── semaphores and the event group ──
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* buf) {
    *buf = {false, 0};
    return buf;
}
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t* buf) {
    *buf = {true, 0};
    return buf;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) {
    if (!s->binary) return pdTRUE;
    if (!s->count && wait) fake_net::pump();   // the waiter sleeps: the control task runs
    if (!s->count) return pdFALSE;
    --s->count;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
    if (s->binary) s->count = 1;
    return pdTRUE;
}
EventGroupHandle_t xEventGroupCreate() {
    s_group.reset(new FakeEventGroup{0});
    return s_group.get();
}
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits) { return g->bits |= bits; }
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t bits) { return g->bits &= ~bits; }
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t, BaseType_t, BaseType_t, TickType_t wait) {
    fake_net::advance(wait);
    return g->bits;
}

// ── esp_timer ──
esp_err_t esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t* out) {
    s_timers.emplace_back(new FakeTimer{args->callback, args->arg, false, 0, 0});
    *out = s_timers.back().get();
    return ESP_OK;
}
esp_err_t esp_timer_delete(esp_timer_handle_t t) {
    for (auto& p : s_timers)
        if (p.get() == t) p.reset();
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us) {
    if (t->active) return ESP_ERR_INVALID_STATE;
    t->active = true;
    t->dueUs = s_nowUs + us;
    t->periodUs = 0;
    return ESP_OK;
}
esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us) {
    const esp_err_t e = esp_timer_start_once(t, us);
    if (e == ESP_OK) t->periodUs = us;
    return e;
}
esp_err_t esp_timer_stop(esp_timer_handle_t t) {
    if (!t->active) return ESP_ERR_INVALID_STATE;
    t->active = false;
    return ESP_OK;
}

// ── events and netif ──
esp_err_t esp_event_loop_create_default() { return ESP_OK; }
esp_err_t esp_event_handler_register(esp_event_base_t base, int32_t id, esp_event_handler_t h, void* arg) {
    s_handlers.push_back({base, id, h, arg});
    return ESP_OK;
}
esp_err_t esp_event_handler_unregister(esp_event_base_t base, int32_t id, esp_event_handler_t h) {
    for (size_t i = s_handlers.size(); i-- > 0;)
        if (s_handlers[i].base == base && s_handlers[i].id == id && s_handlers[i].fn == h)
            s_handlers.erase(s_handlers.begin() + static_cast<long>(i));
    return ESP_OK;
}
esp_err_t esp_event_post(esp_event_base_t base, int32_t id, const void* data, size_t, TickType_t) {
    dispatch(base, id, const_cast<void*>(data));
    return ESP_OK;
}
esp_err_t esp_netif_init() { return ESP_OK; }
esp_netif_t* esp_netif_new(const esp_netif_config_t*) {
    note("netif_new");
    return &s_netif;
}
esp_err_t esp_netif_attach_wifi_station(esp_netif_t*) { return ESP_OK; }
void esp_netif_destroy_default_wifi(void*) { note("netif_destroy"); }
esp_err_t esp_netif_get_ip_info(esp_netif_t*, esp_netif_ip_info_t* out) {
    *out = {};
    out->ip.addr = s_heldIp;
    return ESP_OK;
}

// ── the driver ──
esp_err_t esp_wifi_init(const wifi_init_config_t*) {
    note("wifi_init");
    s_inited = true;
    return ESP_OK;
}
esp_err_t esp_wifi_deinit() {
    note("wifi_deinit");
    s_inited = false;
    return ESP_OK;
}
esp_err_t esp_wifi_start() {
    note("wifi_start");
    s_started = true;
    return ESP_OK;
}
esp_err_t esp_wifi_stop() {
    note("wifi_stop");
    s_started = false;
    return ESP_OK;
}
esp_err_t esp_wifi_connect() {
    note("wifi_connect");
    s_connecting = true;
    return ESP_OK;
}
/* As the driver does: the station that leaves reports it, ASSOC_LEAVE when it
 * was associated, STA_LEAVING when it was still connecting. */
esp_err_t esp_wifi_disconnect() {
    note("wifi_disconnect");
    if (s_associated) fake_net::driverDisconnected(WIFI_REASON_ASSOC_LEAVE);
    else if (s_connecting) fake_net::driverDisconnected(WIFI_REASON_STA_LEAVING);
    return ESP_OK;
}
esp_err_t esp_wifi_set_config(wifi_interface_t, wifi_config_t* cfg) {
    s_config = *cfg;
    return ESP_OK;
}
esp_err_t esp_wifi_set_storage(wifi_storage_t) { return ESP_OK; }
esp_err_t esp_wifi_set_mode(wifi_mode_t) { return ESP_OK; }
esp_err_t esp_wifi_set_default_wifi_sta_handlers() { return ESP_OK; }
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t*, bool) {
    note("wifi_scan");
    return s_started ? ESP_OK : ESP_FAIL;
}
esp_err_t esp_wifi_scan_get_ap_num(uint16_t* n) {
    *n = 1;
    return ESP_OK;
}
esp_err_t esp_wifi_scan_get_ap_records(uint16_t* n, wifi_ap_record_t* out) {
    *n = 1;
    *out = {};
    std::memcpy(out->ssid, "neighbour", 10);
    out->rssi = -40;
    out->authmode = WIFI_AUTH_WPA2_PSK;
    return ESP_OK;
}
esp_err_t esp_wifi_clear_ap_list() { return ESP_OK; }
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* out) {
    *out = {};
    std::memcpy(out->ssid, s_config.sta.ssid, sizeof s_config.sta.ssid);
    out->rssi = -50;
    return ESP_OK;
}

// ── wifi_creds.h ──
void wifi_creds_init() {}
void wifi_creds_snapshot(crosspad::WifiNetworkList& out) { out = fake_net::saved; }
bool wifi_creds_put(const char* ssid, const char* pass) {
    ++fake_net::credWrites;
    fake_net::puts.push_back(std::string(ssid) + "/" + pass);
    return fake_net::saved.put(ssid, pass);
}
bool wifi_creds_promote(const char* ssid) {
    ++fake_net::credWrites;
    return fake_net::saved.promote(ssid);
}
bool wifi_creds_forget(const char* ssid) {
    ++fake_net::credWrites;
    return fake_net::saved.forget(ssid);
}
bool wifi_creds_clear() {
    ++fake_net::credWrites;
    fake_net::saved.clear();
    return true;
}

// ── net_host.h ──
static crosspad::CrosspadStatus s_status;
static bool ble_hold(uint32_t) {
    ++fake_net::bleHeld;
    return true;
}
static void ble_release(bool) { ++fake_net::bleReleased; }
static bool ble_running() { return false; }
extern const NetHost net_host = {&s_status, true, nullptr, ble_hold, ble_release, ble_running};
