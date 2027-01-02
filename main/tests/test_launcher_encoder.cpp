// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's encoder (launcher/main/encoder_frames.hpp).

#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "encoder_frames.hpp"

using launcher::EncoderFrames;

namespace {
/* A and B are bits 2 and 3 of the phase; one click the way the count rises is
 * (1,1) (0,1) (0,0) (1,0) (1,1). */
constexpr uint8_t kRest = 0x0C, kUp[4] = {0x08, 0x00, 0x04, 0x0C}, kDown[4] = {0x04, 0x00, 0x08, 0x0C};
std::vector<uint8_t> frame(uint8_t phase) {
    return {0xF0, CROSSPAD_SYSEX_MANUFACTURER, CROSSPAD_CMD_ENCODER_COUNTER, 5, phase, 0xF7};
}
int feed(EncoderFrames& e, const std::vector<uint8_t>& b) { return e.feed(b.data(), b.size()); }
} // namespace

TEST_CASE("one click is one step, each way") {
    EncoderFrames e;
    CHECK(feed(e, frame(kRest)) == 0);
    int steps = 0;
    for (uint8_t p : kUp) steps += feed(e, frame(p));
    CHECK(steps == 1);
    steps = 0;
    for (uint8_t p : kDown) steps += feed(e, frame(p));
    CHECK(steps == -1);
}

TEST_CASE("in pieces, with other traffic and realtime bytes between") {
    EncoderFrames e;
    std::vector<uint8_t> all = frame(kRest);
    for (uint8_t p : kUp) {
        for (uint8_t b : {0x90, 0x3C, 0x7F}) all.push_back(b);                         // a pad
        for (uint8_t b : {0xF0, 0x7D, 0x50, 0x00, 0xF7}) all.push_back(b);             // the power state
        for (uint8_t b : {0xF0, 0x7D, CROSSPAD_CMD_ENCODER_COUNTER + 0, 1, 2, 3, 4, 5, 6, 0xF7}) all.push_back(b);   // too long
        for (uint8_t b : frame(p)) {
            all.push_back(b);
            all.push_back(0xF8);
        }
    }
    int steps = 0;
    for (uint8_t b : all) steps += e.feed(&b, 1);
    CHECK(steps == 1);
}

TEST_CASE("a frame that lost its end does not swallow the next") {
    EncoderFrames e;
    feed(e, frame(kRest));
    const uint8_t cut[] = {0xF0, 0x7D, CROSSPAD_CMD_ENCODER_COUNTER, 5};
    e.feed(cut, sizeof(cut));
    int steps = 0;
    for (uint8_t p : kUp) steps += feed(e, frame(p));
    CHECK(steps == 1);
}
