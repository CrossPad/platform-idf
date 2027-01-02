// An app's own sound on every bus that should carry it (AppSoundBus.hpp).

#include <catch2/catch_test_macros.hpp>

#include "AppSoundBus.hpp"

#include <array>

namespace {

constexpr uint32_t kFrames = 64;
using Bus = std::array<float, kFrames * 2>;

/// A node whose sound moves on with every mix(): 1, 2, 3, ...
struct Counter : crosspad::IAudioNode {
    float next = 1.0f;
    bool on = true;
    const char* name() const override { return "counter"; }
    bool isGenerator() const override { return true; }
    bool enabled() const override { return on; }
    void mix(float* out, uint32_t frames) override {
        for (uint32_t i = 0; i < frames * 2; ++i) out[i] += next;
        next += 1.0f;
    }
};

Bus filled(float v) { Bus b; b.fill(v); return b; }

}  // namespace

TEST_CASE("every bus gets the same block, over what was on it") {
    Bus scratch = filled(99.0f);   // last block's
    Bus speakers = filled(0.5f), line = filled(0.0f), usb = filled(0.25f);
    Counter node;
    crosspad::AppSoundBus app;
    for (float block = 1.0f; block < 4.0f; block += 1.0f) {
        speakers.fill(0.5f); line.fill(0.0f); usb.fill(0.25f);
        app.begin(scratch.data(), kFrames);
        app.render(node);
        app.addTo(speakers.data(), 1.0f);
        app.addTo(line.data(), 0.5f);
        app.addTo(usb.data(), 2.0f);
        CHECK(app.sounds());
        CHECK(speakers == filled(0.5f + block));
        CHECK(line == filled(0.5f * block));
        CHECK(usb == filled(0.25f + 2.0f * block));
    }
}

TEST_CASE("two nodes are summed") {
    Bus scratch{}, out{};
    Counter a, b;
    b.next = 10.0f;
    crosspad::AppSoundBus app;
    app.begin(scratch.data(), kFrames);
    app.render(a);
    app.render(b);
    app.addTo(out.data(), 1.0f);
    CHECK(out == filled(11.0f));
}

TEST_CASE("no node, or one switched off, adds nothing") {
    Bus scratch = filled(99.0f), out = filled(0.5f);
    Counter off;
    off.on = false;
    crosspad::AppSoundBus app;
    app.begin(scratch.data(), kFrames);
    app.addTo(out.data(), 1.0f);
    app.render(off);
    app.addTo(out.data(), 1.0f);
    CHECK_FALSE(app.sounds());
    CHECK(out == filled(0.5f));
    CHECK(off.next == 1.0f);
}
