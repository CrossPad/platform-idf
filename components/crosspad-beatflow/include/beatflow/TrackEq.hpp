// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* A track's equalizer: a low shelf, a bell in the middle, a high shelf. A band
 * at 0 dB is not run at all, so a beat that uses none pays nothing. */

#include "beatflow/BeatTypes.hpp"

#include <algorithm>
#include <cmath>

namespace beatflow {

class TrackEq {
public:
    static constexpr float kLowHz = 120.0f, kMidHz = 1000.0f, kHighHz = 6000.0f;

    /// The render's: the bands from now on; cheap when nothing changed.
    void set(const int8_t (&db)[kEqBands], uint32_t rate) {
        for (int b = 0; b < kEqBands; ++b) {
            if (db[b] == db_[b] && rate == rate_) continue;
            if (!db_[b]) std::fill(&z_[b][0][0], &z_[b][0][0] + 4, 0.0f);
            db_[b] = db[b];
            if (db[b]) design(b, (float)rate);
        }
        rate_ = rate;
    }
    bool active() const { return db_[0] || db_[1] || db_[2]; }

    /// Interleaved stereo in place.
    void process(float* io, uint32_t frames) {
        for (int b = 0; b < kEqBands; ++b) {
            if (!db_[b]) continue;
            const Coef c = c_[b];
            for (int ch = 0; ch < 2; ++ch) {
                float z1 = z_[b][ch][0], z2 = z_[b][ch][1];
                float* p = io + ch;
                for (uint32_t i = 0; i < frames; ++i, p += 2) {
                    const float x = *p, y = c.b0 * x + z1;
                    z1 = c.b1 * x - c.a1 * y + z2;
                    z2 = c.b2 * x - c.a2 * y;
                    *p = y;
                }
                z_[b][ch][0] = std::fabs(z1) > 1e-9f ? z1 : 0.0f;
                z_[b][ch][1] = std::fabs(z2) > 1e-9f ? z2 : 0.0f;
            }
        }
    }

private:
    struct Coef { float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };

    void design(int band, float rate) {          // the RBJ cookbook's
        const float hz = band == kEqLow ? kLowHz : band == kEqMid ? kMidHz : kHighHz;
        const float A = std::pow(10.0f, (float)db_[band] / 40.0f), w = 6.2831853f * hz / rate;
        const float cs = std::cos(w), sn = std::sin(w);
        float b0, b1, b2, a0, a1, a2;
        if (band == kEqMid) {
            const float al = sn / (2.0f * 0.8f);
            b0 = 1 + al * A; b1 = -2 * cs; b2 = 1 - al * A;
            a0 = 1 + al / A; a1 = -2 * cs; a2 = 1 - al / A;
        } else {
            const float k = std::sqrt(2.0f * A) * sn, s = band == kEqLow ? 1.0f : -1.0f;   // 2 sqrt(A) alpha, slope 1
            b0 = A * ((A + 1) - s * (A - 1) * cs + k);
            b1 = s * 2 * A * ((A - 1) - s * (A + 1) * cs);
            b2 = A * ((A + 1) - s * (A - 1) * cs - k);
            a0 = (A + 1) + s * (A - 1) * cs + k;
            a1 = -s * 2 * ((A - 1) + s * (A + 1) * cs);
            a2 = (A + 1) + s * (A - 1) * cs - k;
        }
        c_[band] = {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
    }

    int8_t   db_[kEqBands] = {};
    uint32_t rate_ = 0;
    Coef     c_[kEqBands];
    float    z_[kEqBands][2][2] = {};
};

} // namespace beatflow
