// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace crosspad {
struct PadAnimator {
    int errors = 0;
    void startProgress() {}
    void setProgress(float) {}
    void playError() { ++errors; }
    void playSuccess() {}
};
PadAnimator &getPadAnimator();
} // namespace crosspad
