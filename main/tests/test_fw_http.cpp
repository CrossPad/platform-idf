// The updater's requests (components/crosspad-fw/fw_http.cpp) against a client
// that plays a slow, a silent and a dead server. Time is the test's own.
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "fw_host.h"
#include "fw_http.h"

struct esp_http_client {
    int timeoutMs;
    bool async, opened;
    int polls;
    std::map<std::string, std::string> headers;
    void* user;
    bool gone;   // the server has closed this connection
};

namespace {

struct World {
    int64_t ms = 1000;
    int deadConnects = 0;       // so many clients whose TCP connection never comes up
    int connectMs = 10;         // the others' take this long
    int handshakePolls = 3;     // steps before the handshake is done
    bool handshakeFails = false;
    bool answers = true;        // the server sends a status line
    int status = 200;
    int bodyStalls = 0;         // reads that time out before the body comes
    std::string body = "catalog";

    int clients = 0, alive = 0, bodyAt = 0;
    int requests = 0;
    int lastTimeoutMs = 0;      // of the last answer read
    bool closesIdle = false;    // a connection is good for one request, and says nothing of it
    bool persistent = true;
    std::string auth;           // the board's token, "" for no account
    std::vector<std::string> ranges, auths;   // of each request
    int fds[2] = {-1, -1};
    bool silent = false;        // the request is out and no answer comes: a second each 100 ms
    int64_t cancelAt = -1;      // from then on the job is to end
    World() { socketpair(AF_UNIX, SOCK_STREAM, 0, fds); }
    ~World() { close(fds[0]); close(fds[1]); }
};
World* w;

bool cancelled() { return w->cancelAt >= 0 && w->ms >= w->cancelAt; }

struct Got {
    bool ok;
    std::string body;
    FwHttpReply reply;
};
Got get(bool withCancel, const char* url = "https://host/x") {
    char buf[64];
    size_t len = 0;
    Got g;
    g.ok = fw_http_get_buffer(url, buf, sizeof buf, &len, &g.reply, withCancel ? cancelled : nullptr);
    g.body.assign(buf, len);
    CHECK(w->alive == 0);
    return g;
}

}  // namespace

static bool host_auth(const char*, char* out, size_t n, uint32_t*) {
    if (w->auth.empty()) return false;
    snprintf(out, n, "%s", w->auth.c_str());
    return true;
}
static FwHost with_keep() {
    FwHost h{"CrossPad", nullptr, host_auth};
    h.keepConnectionMs = 120000;
    return h;
}
extern const FwHost fw_host = with_keep();
extern "C" const esp_app_desc_t* esp_app_get_description(void) {
    static const esp_app_desc_t app = {"1.0.0"};
    return &app;
}
int64_t esp_timer_get_time(void) { return (w->ms += w->silent ? 1000 : 1) * 1000; }

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* c) {
    ++w->clients;
    ++w->alive;
    return new esp_http_client{c->timeout_ms, c->is_async, false, 0, {}, c->user_data, false};
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char* key, const char* value) {
    h->headers[key] = value;
    return ESP_OK;
}
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t h, const char* key) { h->headers.erase(key); return ESP_OK; }
esp_err_t esp_http_client_set_url(esp_http_client_handle_t, const char*) { return ESP_OK; }
esp_err_t esp_http_client_set_user_data(esp_http_client_handle_t h, void* user) { h->user = user; return ESP_OK; }
bool esp_http_client_is_persistent_connection(esp_http_client_handle_t) { return w->persistent; }
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t h, int ms) { h->timeoutMs = ms; return ESP_OK; }
esp_err_t esp_http_client_open(esp_http_client_handle_t h, int) {
    if (w->clients <= w->deadConnects || (!h->opened && w->connectMs > h->timeoutMs)) {
        w->ms += h->timeoutMs;
        return h->async ? ESP_ERR_HTTP_EAGAIN : ESP_ERR_HTTP_CONNECT;
    }
    w->ms += h->opened ? 10 : w->connectMs;
    h->opened = true;
    if (h->async && h->polls++ < w->handshakePolls) return ESP_ERR_HTTP_EAGAIN;
    if (w->handshakeFails) return ESP_ERR_HTTP_CONNECT;
    ++w->requests;
    w->bodyAt = 0;
    w->ranges.push_back(h->headers.count("Range") ? h->headers["Range"] : "");
    w->auths.push_back(h->headers.count("Authorization") ? h->headers["Authorization"] : "");
    if (w->answers) CHECK(write(w->fds[1], "H", 1) == 1);   // readable from here on
    return ESP_OK;
}
int esp_http_client_write(esp_http_client_handle_t, const char*, int n) { return n; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h) {
    if (h->gone) return ESP_FAIL;
    h->gone = w->closesIdle;
    if (w->answers) {
        if (h->user) static_cast<FwHttpReply*>(h->user)->dateUnix = w->requests;
        return static_cast<int64_t>(w->body.size());
    }
    w->ms += h->timeoutMs;
    return -ESP_ERR_HTTP_EAGAIN;
}
int esp_http_client_get_status_code(esp_http_client_handle_t h) { return w->answers && !(h->gone && !w->closesIdle) ? w->status : -1; }
int esp_http_client_get_socket(esp_http_client_handle_t) {
    w->silent = !w->answers;
    return w->fds[0];
}
int esp_http_client_read(esp_http_client_handle_t h, char* out, int n) {
    w->lastTimeoutMs = h->timeoutMs;
    if (w->bodyStalls > 0) {
        --w->bodyStalls;
        w->ms += h->timeoutMs;
        return -ESP_ERR_HTTP_EAGAIN;
    }
    const int left = static_cast<int>(w->body.size()) - w->bodyAt;
    const int take = left < 3 ? left : (n < 3 ? n : 3);
    std::memcpy(out, w->body.data() + w->bodyAt, take);
    w->bodyAt += take;
    return take;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t) {
    return w->bodyAt == static_cast<int>(w->body.size());
}
esp_err_t esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h) {
    --w->alive;
    delete h;
    return ESP_OK;
}

TEST_CASE("a request with and without a cancel brings the same body", "[fw][http]") {
    for (const bool withCancel : {false, true}) {
        World world;
        w = &world;
        const Got g = get(withCancel);
        CHECK(g.ok);
        CHECK(g.body == "catalog");
        CHECK(g.reply.status == 200);
        CHECK(world.clients == 1);
    }
}

TEST_CASE("a request without an answer has no status", "[fw][http]") {
    World world;
    w = &world;
    world.answers = false;
    const Got g = get(false);
    CHECK_FALSE(g.ok);
    CHECK(g.reply.status == 0);
    CHECK(g.reply.err != ESP_OK);
}

TEST_CASE("a cancellable request gives up on a silent server like any other", "[fw][http]") {
    World world;
    w = &world;
    world.answers = false;
    const Got g = get(true);
    CHECK_FALSE(g.ok);
    CHECK(g.reply.status == 0);
    CHECK(g.reply.err == ESP_ERR_TIMEOUT);
    CHECK(world.ms > 15000);
}

TEST_CASE("a connection that does not come up is made again", "[fw][http]") {
    World world;
    w = &world;
    SECTION("until one does") {
        world.deadConnects = 2;
        const Got g = get(true);
        CHECK(g.ok);
        CHECK(world.clients == 3);
    }
    SECTION("with more time, on a link where it takes long") {
        world.connectMs = 3500;
        const Got g = get(true);
        CHECK(g.ok);
    }
    SECTION("for as long as a request may take") {
        world.deadConnects = 99;
        const Got g = get(true);
        CHECK_FALSE(g.ok);
        CHECK(g.reply.err == ESP_ERR_TIMEOUT);
        CHECK(world.ms > 15000);
        CHECK(world.ms < 21000);
    }
}

TEST_CASE("a refused connection is not tried again", "[fw][http]") {
    World world;
    w = &world;
    world.handshakeFails = true;
    const Got g = get(true);
    CHECK_FALSE(g.ok);
    CHECK(g.reply.status == 0);
    CHECK(world.clients == 1);
}

TEST_CASE("a cancel ends each wait of a request", "[fw][http]") {
    World world;
    w = &world;
    int within = 300;
    SECTION("the connection") { world.deadConnects = 99; within = 4100; }
    SECTION("the handshake") { world.handshakePolls = 1 << 20; }
    SECTION("the answer") { world.answers = false; within = 2100; }
    SECTION("the body") { world.bodyStalls = 1 << 20; }
    world.cancelAt = 3000;
    const Got g = get(true);
    CHECK_FALSE(g.ok);
    CHECK(g.reply.err == ESP_ERR_INVALID_STATE);
    CHECK(world.ms < 3000 + within);
}

TEST_CASE("a body that comes in late pieces is read to its end", "[fw][http]") {
    World world;
    w = &world;
    world.bodyStalls = 100;   // 10 s
    const Got g = get(true);
    CHECK(g.ok);
    CHECK(g.body == "catalog");
}

namespace {
bool take(const uint8_t* data, size_t n, void* ctx) {
    static_cast<std::string*>(ctx)->append(reinterpret_cast<const char*>(data), n);
    return true;
}
bool stream(FwHttpKeep& keep, uint64_t offset, std::string* body, FwHttpReply* r) {
    uint8_t chunk[16];
    body->clear();
    return fw_http_get_stream("https://host/file", offset, 0, take, body, chunk, sizeof chunk, r, &keep);
}
}  // namespace

TEST_CASE("requests with one keep go over one connection", "[fw][http]") {
    World world;
    w = &world;
    world.auth = "Bearer t";
    {
        FwHttpKeep keep;
        std::string body;
        FwHttpReply first, second;
        world.status = 206;   // no Content-Range here: refused after its headers, so not kept
        CHECK_FALSE(stream(keep, 5, &body, &first));
        CHECK(first.rangeMismatch);
        CHECK(world.alive == 0);
        world.status = 200;
        CHECK(stream(keep, 0, &body, &first));
        CHECK(world.alive == 1);
        CHECK(stream(keep, 0, &body, &second));
        CHECK(body == "catalog");
        CHECK(first.dateUnix == 2);    // each answer in its own reply
        CHECK(second.dateUnix == 3);
        CHECK(second.authSent);
        CHECK(world.clients == 2);
        char buf[64];
        size_t len = 0;
        CHECK(fw_http_get_buffer("https://host/x", buf, sizeof buf, &len, &second, nullptr, &keep));
        CHECK(world.clients == 2);
        CHECK(world.auths == std::vector<std::string>(4, "Bearer t"));
        world.status = 206;   // a resume asks for its range, the one after it does not
        stream(keep, 7, &body, &second);
        world.status = 200;
        CHECK(stream(keep, 0, &body, &second));
        CHECK(world.ranges == std::vector<std::string>{"bytes=5-", "", "", "", "bytes=7-", ""});
    }
    CHECK(world.alive == 0);
}

TEST_CASE("a kept connection the server closed is made again", "[fw][http]") {
    World world;
    w = &world;
    {
        FwHttpKeep keep;
        std::string body;
        FwHttpReply r;
        CHECK(stream(keep, 0, &body, &r));
        world.closesIdle = true;
        CHECK(stream(keep, 0, &body, &r));   // the last one this connection answers
        CHECK(world.clients == 1);
        world.closesIdle = false;
        CHECK(stream(keep, 0, &body, &r));
        CHECK(body == "catalog");
        CHECK(r.status == 200);
        CHECK(world.clients == 2);
        CHECK(world.alive == 1);
    }
    CHECK(world.alive == 0);
}

TEST_CASE("a connection that cannot serve the next request is not kept for it", "[fw][http]") {
    World world;
    w = &world;
    FwHttpKeep keep;
    std::string body;
    FwHttpReply r;
    SECTION("the server ends it") { world.persistent = false; }
    CHECK(stream(keep, 0, &body, &r));
    SECTION("too old") { world.ms += 130000; }
    SECTION("the board was linked meanwhile") { world.auth = "Bearer t"; }
    CHECK(stream(keep, 0, &body, &r));
    CHECK(world.clients == 2);
    CHECK(r.authSent == !world.auth.empty());
}

TEST_CASE("the connection of a cancellable request serves the ones after it", "[fw][http]") {
    World world;
    w = &world;
    {
        FwHttpKeep keep;
        char buf[64];
        size_t len = 0;
        FwHttpReply r;
        CHECK(fw_http_get_buffer("https://host/catalog", buf, sizeof buf, &len, &r, cancelled, &keep));
        std::string body;
        world.bodyStalls = 0;
        CHECK(stream(keep, 0, &body, &r));
        CHECK(body == "catalog");
        CHECK(world.clients == 1);
        CHECK(world.lastTimeoutMs == 15000);   // not the slices a cancel is looked for in
    }
    CHECK(world.alive == 0);
}

TEST_CASE("a connection idle for a minute is used, and not waited for long", "[fw][http]") {
    World world;
    w = &world;
    FwHttpKeep keep;
    std::string body;
    FwHttpReply r;
    CHECK(stream(keep, 0, &body, &r));
    world.ms += 60000;
    SECTION("it is there") {
        CHECK(stream(keep, 0, &body, &r));
        CHECK(world.clients == 1);
        CHECK(world.lastTimeoutMs == 15000);   // the body has its time again
    }
    SECTION("it is gone and nobody says so") {
        world.answers = false;
        const int64_t began = world.ms;
        CHECK_FALSE(stream(keep, 0, &body, &r));
        CHECK(world.clients == 2);             // and the new one waited as long as ever
        CHECK(world.ms - began >= 19000);
        CHECK(world.ms - began < 20000);
    }
}
