#include "fw_http.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "crosspad/fw/FwAccount.hpp"
#include "crosspad/fw/HttpDate.hpp"
#include "fw_host.h"

static const char* TAG = "fw_http";
static constexpr int kTimeoutMs = 15000;
/* A request that can be cancelled: how long each wait is between two looks at `cancel`. */
static constexpr int kConnectSliceMs = 2000;      // the first connection's, each next one gets 1 s more ...
static constexpr int kConnectSliceMaxMs = 4000;   // ... up to this
static constexpr int kWaitSliceMs = 100;
static constexpr int kHandshakePollMs = 10;
static constexpr int64_t kUsPerMs = 1000;
static constexpr int kRxBuffer = 2048;
static constexpr int kTxBuffer = 1024;
static constexpr int64_t kKeepMaxMs = 20000;   // an idle connection, unless FwHost::keepConnectionMs says more
static constexpr int64_t kKeepFreshMs = 5000;
static constexpr int kOldKeptTimeoutMs = 4000;   // one idle for longer may be gone without a word: not 15 s for that
static constexpr int kStatusOk = 200;
static constexpr int kStatusPartial = 206;
static constexpr int kStatusUnauthorized = 401;
static constexpr char kHttps[] = "https://";
static constexpr size_t kUserAgentMax = 48;
static constexpr size_t kRangeHeaderMax = 40;   // "bytes=" + 20 digits + "-"
static constexpr size_t kAuthHeaderMax = sizeof("Bearer ") + crosspad::kFwDeviceTokenLen;

static bool is_https(const char* url) { return strncmp(url, kHttps, sizeof kHttps - 1) == 0; }

static esp_err_t on_event(esp_http_client_event_t* e) {
    if (e->event_id != HTTP_EVENT_ON_HEADER || !e->user_data) return ESP_OK;
    auto* r = static_cast<FwHttpReply*>(e->user_data);
    if (strcasecmp(e->header_key, "Date") == 0) {
        int64_t t = 0;
        if (crosspad::parseHttpDate(e->header_value, t)) r->dateUnix = t;
    } else if (strcasecmp(e->header_key, "Content-Range") == 0) {
        unsigned long long start = 0, end = 0, total = 0;
        if (sscanf(e->header_value, "bytes %llu-%llu/%llu", &start, &end, &total) == 3) {
            r->rangeStart = static_cast<int64_t>(start);
            r->rangeTotal = static_cast<int64_t>(total);
        } else if (sscanf(e->header_value, "bytes %llu-%llu/*", &start, &end) == 2) {
            r->rangeStart = static_cast<int64_t>(start);
        }
    }
    return ESP_OK;
}

/* `connectMs`: an asynchronous client whose connection has that long to come up.
 * The one place the device token is attached: FwHost::authHeader
 * answers only for a linked board and a URL under CROSSPAD_ACCOUNT_URL. */
static esp_http_client_handle_t open_client(const char* url, FwHttpReply* r, esp_http_client_method_t method,
                                            int connectMs = 0) {
    esp_http_client_config_t c = {};
    c.url = url;
    c.method = method;
    c.timeout_ms = connectMs ? connectMs : kTimeoutMs;
    c.is_async = connectMs != 0;
    c.buffer_size = kRxBuffer;
    c.buffer_size_tx = kTxBuffer;
    c.event_handler = on_event;
    c.user_data = r;
    char auth[kAuthHeaderMax];
    r->authSent = fw_host.authHeader && fw_host.authHeader(url, auth, sizeof auth, &r->authGen);
    // A redirect would carry the header to wherever it points.
    c.disable_auto_redirect = r->authSent;
    if (is_https(url)) c.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (h && r->authSent) esp_http_client_set_header(h, "Authorization", auth);   // copied by the client
    memset(auth, 0, sizeof auth);
    return h;
}

static int64_t now_ms() { return esp_timer_get_time() / kUsPerMs; }

/* The status line and the headers of a request that was sent. */
static bool fetch_headers(esp_http_client_handle_t h, FwHttpReply* r) {
    r->contentLength = esp_http_client_fetch_headers(h);
    const int status = esp_http_client_get_status_code(h);
    if (status <= 0) {   // the client says -1 when nothing came
        r->contentLength = -1;
        r->err = ESP_FAIL;
        return false;
    }
    r->status = status;
    // The website no longer knows this token: the board is unlinked, unless it linked again meanwhile.
    if (r->status == kStatusUnauthorized && r->authSent) fw_host.authRejected(r->authGen);
    return true;
}

static void set_user_agent(esp_http_client_handle_t h) {
    char ua[kUserAgentMax];
    snprintf(ua, sizeof ua, "CrossPad/%s", esp_app_get_description()->version);
    esp_http_client_set_header(h, "User-Agent", ua);
}

/* Sends the request (`body`, when given, as application/json) and reads the
 * status line and headers. */
static bool begin(esp_http_client_handle_t h, uint64_t offset, const char* body, FwHttpReply* r) {
    set_user_agent(h);
    if (offset > 0) {
        char range[kRangeHeaderMax];
        snprintf(range, sizeof range, "bytes=%llu-", static_cast<unsigned long long>(offset));
        esp_http_client_set_header(h, "Range", range);
    }
    const int bodyLen = body ? static_cast<int>(strlen(body)) : 0;
    if (body) esp_http_client_set_header(h, "Content-Type", "application/json");
    r->err = esp_http_client_open(h, bodyLen);
    if (r->err != ESP_OK) return false;
    if (bodyLen > 0 && esp_http_client_write(h, body, bodyLen) != bodyLen) {
        r->err = ESP_FAIL;
        return false;
    }
    return fetch_headers(h, r);
}

static void finish(esp_http_client_handle_t h) {
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
}

struct FwHttpKeeper {
    static esp_http_client_handle_t take(FwHttpKeep& k) {
        auto h = static_cast<esp_http_client_handle_t>(k.client_);
        k.client_ = nullptr;
        return h;
    }
    /* The idle client made ready for `url`, null when there is none that fits. */
    static esp_http_client_handle_t reuse(FwHttpKeep& k, const char* url, FwHttpReply* r) {
        esp_http_client_handle_t h = take(k);
        if (!h) return nullptr;
        const int64_t idle = now_ms() - k.sinceMs_;
        char auth[kAuthHeaderMax];
        r->authSent = fw_host.authHeader && fw_host.authHeader(url, auth, sizeof auth, &r->authGen);
        // set_url closes the connection itself when the server is another one.
        const bool fits = r->authSent == k.auth_ && idle < std::max<int64_t>(kKeepMaxMs, fw_host.keepConnectionMs) &&
                          esp_http_client_set_url(h, url) == ESP_OK &&
                          (!r->authSent || esp_http_client_set_header(h, "Authorization", auth) == ESP_OK);
        memset(auth, 0, sizeof auth);
        if (!fits) {
            finish(h);
            return nullptr;
        }
        esp_http_client_set_user_data(h, r);
        esp_http_client_delete_header(h, "Range");
        if (idle > kKeepFreshMs) esp_http_client_set_timeout_ms(h, kOldKeptTimeoutMs);
        return h;
    }
    /* After an answer read to its end. */
    static void put(FwHttpKeep& k, esp_http_client_handle_t h, bool auth) {
        if (!esp_http_client_is_persistent_connection(h)) {
            finish(h);
            return;
        }
        esp_http_client_set_timeout_ms(h, kTimeoutMs);   // read_body() waits in slices
        k.client_ = h;
        k.auth_ = auth;
        k.sinceMs_ = now_ms();
    }
};

FwHttpKeep::~FwHttpKeep() {
    if (esp_http_client_handle_t h = FwHttpKeeper::take(*this)) finish(h);
}

/* A GET sent and its headers read, over `keep`'s connection when it has one.
 * The server may have closed that one meanwhile: then once more over a new one. */
static esp_http_client_handle_t start_get(const char* url, uint64_t offset, FwHttpReply* out, FwHttpKeep* keep) {
    if (esp_http_client_handle_t h = keep ? FwHttpKeeper::reuse(*keep, url, out) : nullptr) {
        if (begin(h, offset, nullptr, out)) {
            esp_http_client_set_timeout_ms(h, kTimeoutMs);
            return h;
        }
        finish(h);
    }
    *out = FwHttpReply{};
    esp_http_client_handle_t h = open_client(url, out, HTTP_METHOD_GET);
    if (!h) {
        out->err = ESP_ERR_NO_MEM;
        return nullptr;
    }
    if (begin(h, offset, nullptr, out)) return h;
    finish(h);
    return nullptr;
}

static void end_get(esp_http_client_handle_t h, bool whole, const FwHttpReply& r, FwHttpKeep* keep) {
    if (keep && whole) FwHttpKeeper::put(*keep, h, r.authSent);
    else finish(h);
}

/* The connection of a request that can be cancelled, and the request sent.
 * null: out->err. The client's own connect returns only when it is up or has
 * failed; the asynchronous one returns after each step. It has two traps: a TCP
 * connection that is not up when its first call returns never will be (IDF
 * waits on an empty set from then on), so the client is made again, with more
 * time for a link where it takes long; and reads
 * from its non-blocking socket log an error for half a TLS record, so the
 * socket is an ordinary one once the handshake is done. http:// has no
 * asynchronous connect: it is waited for. */
static esp_http_client_handle_t open_cancellable(const char* url, FwHttpReply* r, FwHttpCancel cancel) {
    const bool async = is_https(url);
    const int64_t until = now_ms() + kTimeoutMs;
    for (int connectMs = kConnectSliceMs;; connectMs = std::min(connectMs + 1000, kConnectSliceMaxMs)) {
        esp_http_client_handle_t h = open_client(url, r, HTTP_METHOD_GET, async ? connectMs : 0);
        if (!h) {
            r->err = ESP_ERR_NO_MEM;
            return nullptr;
        }
        set_user_agent(h);
        const int64_t began = now_ms();
        r->err = esp_http_client_open(h, 0);
        const bool up = now_ms() - began < connectMs;
        while (r->err == ESP_ERR_HTTP_EAGAIN && up && now_ms() < until && !cancel()) {
            vTaskDelay(pdMS_TO_TICKS(kHandshakePollMs));
            r->err = esp_http_client_open(h, 0);
        }
        if (r->err == ESP_OK) {
            if (async) {
                const int fd = esp_http_client_get_socket(h);
                const timeval tv = {kTimeoutMs / 1000, 0};
                fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
                esp_http_client_set_timeout_ms(h, kTimeoutMs);
            }
            return h;
        }
        esp_http_client_close(h);
        esp_http_client_cleanup(h);
        if (cancel()) {
            r->err = ESP_ERR_INVALID_STATE;
            return nullptr;
        }
        if (r->err != ESP_ERR_HTTP_EAGAIN) return nullptr;
        if (now_ms() >= until) {
            r->err = ESP_ERR_TIMEOUT;
            return nullptr;
        }
    }
}

/* The answer's first bytes are there: nothing was sent before the request, so
 * none of them can be in the TLS layer already. */
static bool wait_answer(esp_http_client_handle_t h, FwHttpReply* r, FwHttpCancel cancel) {
    const int fd = esp_http_client_get_socket(h);
    for (const int64_t until = now_ms() + kTimeoutMs; now_ms() < until;) {
        if (cancel()) {
            r->err = ESP_ERR_INVALID_STATE;
            return false;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd, &readable);
        timeval tv = {0, kWaitSliceMs * 1000};
        if (select(fd + 1, &readable, nullptr, nullptr, &tv) != 0) return true;   // an error is the read's to tell
    }
    r->err = ESP_ERR_TIMEOUT;
    return false;
}

/* The rest of the body into buf after the headers; false on a transport error,
 * a body that does not fit, or `cancel`. */
static bool read_body(esp_http_client_handle_t h, char* buf, size_t cap, size_t* len, FwHttpReply* out,
                      FwHttpCancel cancel) {
    bool ok = true;
    if (cancel) esp_http_client_set_timeout_ms(h, kWaitSliceMs);
    int64_t until = now_ms() + kTimeoutMs;
    while (ok && *len + 1 < cap) {
        if (cancel && cancel()) {
            out->err = ESP_ERR_INVALID_STATE;
            ok = false;
            break;
        }
        const int n = esp_http_client_read(h, buf + *len, static_cast<int>(cap - 1 - *len));
        if (cancel && n == -ESP_ERR_HTTP_EAGAIN && now_ms() < until) continue;
        until = now_ms() + kTimeoutMs;
        if (n < 0) {
            out->err = ESP_FAIL;
            ok = false;
        } else if (n == 0) {
            break;
        } else {
            *len += static_cast<size_t>(n);
        }
    }
    if (ok && !esp_http_client_is_complete_data_received(h)) {
        out->err = (*len + 1 >= cap) ? ESP_ERR_INVALID_SIZE : ESP_ERR_INVALID_RESPONSE;
        ok = false;
    }
    buf[*len] = '\0';
    return ok;
}

bool fw_http_get_buffer(const char* url, char* buf, size_t cap, size_t* len, FwHttpReply* out, FwHttpCancel cancel,
                        FwHttpKeep* keep) {
    *out = FwHttpReply{};
    *len = 0;
    if (cap == 0) return false;
    buf[0] = '\0';
    esp_http_client_handle_t h = cancel ? open_cancellable(url, out, cancel) : start_get(url, 0, out, keep);
    const bool ok = h && (!cancel || (wait_answer(h, out, cancel) && fetch_headers(h, out))) &&
                    out->status == kStatusOk && read_body(h, buf, cap, len, out, cancel);
    if (h) end_get(h, ok, *out, keep);
    if (!ok && !(cancel && out->err == ESP_ERR_INVALID_STATE)) ESP_LOGW(TAG, "GET %s: status %d, %s", url, out->status, esp_err_to_name(out->err));
    return ok;
}

bool fw_http_get_stream(const char* url, uint64_t offset, uint64_t expectedTotal, FwHttpSink sink, void* ctx,
                        uint8_t* chunk, size_t chunkLen, FwHttpReply* out, FwHttpKeep* keep) {
    *out = FwHttpReply{};
    esp_http_client_handle_t h = start_get(url, offset, out, keep);
    if (!h) return false;
    const bool whole = out->status == kStatusOk;
    bool ok = (offset == 0 && whole) || (offset > 0 && out->status == kStatusPartial);
    if (ok && offset > 0) {
        // A 206 for some other range would splice foreign bytes into the file.
        out->rangeMismatch = out->rangeStart != static_cast<int64_t>(offset) ||
                             (expectedTotal > 0 && out->rangeTotal != static_cast<int64_t>(expectedTotal));
        ok = !out->rangeMismatch;
    }
    while (ok) {
        const int n = esp_http_client_read(h, reinterpret_cast<char*>(chunk), static_cast<int>(chunkLen));
        if (n < 0) {
            out->err = ESP_FAIL;
            ok = false;
        } else if (n == 0) {
            break;
        } else if (!sink(chunk, static_cast<size_t>(n), ctx)) {
            out->err = ESP_ERR_INVALID_STATE;
            ok = false;
        }
    }
    if (ok && !esp_http_client_is_complete_data_received(h)) {
        out->err = ESP_ERR_INVALID_RESPONSE;   // the connection ended early: resumable
        ok = false;
    }
    end_get(h, ok, *out, keep);
    return ok;
}

bool fw_http_post_json(const char* url, const char* body, char* buf, size_t cap, size_t* len, FwHttpReply* out) {
    *out = FwHttpReply{};
    *len = 0;
    if (cap == 0) return false;
    buf[0] = '\0';
    esp_http_client_handle_t h = open_client(url, out, HTTP_METHOD_POST);
    if (!h) {
        out->err = ESP_ERR_NO_MEM;
        return false;
    }
    const bool ok = begin(h, 0, body, out) && read_body(h, buf, cap, len, out, nullptr);
    finish(h);
    if (!ok) ESP_LOGW(TAG, "POST %s: status %d, %s", url, out->status, esp_err_to_name(out->err));
    return ok;
}
