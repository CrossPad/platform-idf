// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "crosspad/protocol/SysExProtocol.h"
#include "crosspad/stm32/EncoderDetents.hpp"

namespace launcher {

/** The encoder's steps out of the STM's byte stream (F0 7D <encoder> count
 *  phase F7); everything else in it is left alone. In the order it came, in
 *  pieces of any size. */
class EncoderFrames {
public:
    /// The steps that are complete with these bytes, + where the STM's count rises.
    int feed(const uint8_t* data, size_t len) {
        int steps = 0;
        for (size_t i = 0; i < len; ++i) {
            const uint8_t b = data[i];
            if (b >= 0xF8) continue;   // a realtime byte may stand inside a frame
            if (b == CROSSPAD_SYSEX_START) {
                n_ = 0;
                in_ = true;
            } else if (b & 0x80) {
                if (b == CROSSPAD_SYSEX_END && in_ && n_ == 4 && frame_[0] == CROSSPAD_SYSEX_MANUFACTURER &&
                    frame_[1] == CROSSPAD_CMD_ENCODER_COUNTER)
                    steps += detents_.update(frame_[3]);
                in_ = false;
            } else if (in_) {
                if (n_ < sizeof(frame_)) frame_[n_++] = b;
                else in_ = false;   // longer than the encoder's
            }
        }
        return steps;
    }

private:
    crosspad::EncoderDetents detents_;
    uint8_t frame_[4] = {};
    uint8_t n_ = 0;
    bool in_ = false;
};

} // namespace launcher
