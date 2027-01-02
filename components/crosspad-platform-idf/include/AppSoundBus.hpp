// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "crosspad/audio/IAudioNode.hpp"
#include "crosspad/dsp/AudioKernels.hpp"

#include <cstdint>
#include <cstring>

namespace crosspad {

/// The sound of the nodes an app adds (IdfAudioModule::addNode), which are no
/// mixer channels: rendered once a block into a buffer of its own, then added
/// to every bus that should carry it. A node's mix() moves its clock on, so it
/// cannot be called once per bus.
class AppSoundBus {
public:
    /// @p buf holds @p frames stereo frames and stays the caller's.
    void begin(float* buf, uint32_t frames) { buf_ = buf; frames_ = frames; sounds_ = false; }

    void render(IAudioNode& node) {
        if (!node.enabled() || !node.isGenerator()) return;
        if (!sounds_) std::memset(buf_, 0, sizeof(float) * 2 * frames_);
        node.mix(buf_, frames_);
        sounds_ = true;
    }

    /// Whether a node was rendered into this block.
    bool sounds() const { return sounds_; }

    void addTo(float* bus, float gain) const {
        if (sounds_ && gain > 0.0f) dsp::mac(bus, buf_, gain, frames_ * 2);
    }

private:
    float*   buf_    = nullptr;
    uint32_t frames_ = 0;
    bool     sounds_ = false;
};

} // namespace crosspad
