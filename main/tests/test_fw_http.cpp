// The updater's requests (components/crosspad-fw/fw_http.cpp) against a client
// that plays a slow, a silent and a dead server. Time is the test's own.
#include <cstring>
#include <functional>
#include <string>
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

extern const FwHost fw_host = {};
extern "C" const esp_app_desc_t* esp_app_get_description(void) {
    static const esp_app_desc_t app = {"1.0.0"};
    return &app;
}
int64_t esp_timer_get_time(void) { return (w->ms += w->silent ? 1000 : 1) * 1000; }

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* c) {
    ++w->clients;
    ++w->alive;
    return new esp_http_client{c->timeout_ms, c->is_async, false, 0};
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char*, const char*) { return ESP_OK; }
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
    if (w->answers) CHECK(write(w->fds[1], "H", 1) == 1);   // readable from here on
    return ESP_OK;
}
int esp_http_client_write(esp_http_client_handle_t, const char*, int n) { return n; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h) {
    if (w->answers) return static_cast<int64_t>(w->body.size());
    w->ms += h->timeoutMs;
    return -ESP_ERR_HTTP_EAGAIN;
}
int esp_http_client_get_status_code(esp_http_client_handle_t) { return w->answers ? w->status : -1; }
int esp_http_client_get_socket(esp_http_client_handle_t) {
    w->silent = !w->answers;
    return w->fds[0];
}
int esp_http_client_read(esp_http_client_handle_t h, char* out, int n) {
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
