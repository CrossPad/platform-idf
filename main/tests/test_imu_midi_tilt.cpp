// Host tests for Motion MIDI's left/right tilt (main/include/imu_midi_tilt.h).
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>

#include "imu_midi_tilt.h"

using Catch::Matchers::WithinAbs;

TEST_CASE("a board lying face up reads zero tilt")
{
    CHECK_THAT(imu_midi_tilt_left_right(180.0f), WithinAbs(0.0, 1e-4));
    CHECK_THAT(imu_midi_tilt_left_right(-180.0f), WithinAbs(0.0, 1e-4));
    // The bench board at rest, 2026-12-26.
    CHECK_THAT(imu_midi_tilt_left_right(-178.61f), WithinAbs(1.39, 1e-3));
}

TEST_CASE("rocking through flat does not step")
{
    // The fused roll flips from +179 to -179 here; the tilt must not.
    CHECK_THAT(imu_midi_tilt_left_right(179.0f), WithinAbs(-1.0, 1e-4));
    CHECK_THAT(imu_midi_tilt_left_right(-179.0f), WithinAbs(1.0, 1e-4));

    float previous = imu_midi_tilt_left_right(135.0f);
    for (float roll = 135.5f; roll <= 225.0f; roll += 0.5f) {
        const float fused = roll > 180.0f ? roll - 360.0f : roll;
        const float tilt = imu_midi_tilt_left_right(fused);
        CHECK(std::fabs(tilt - previous) < 0.6f);
        previous = tilt;
    }
}

TEST_CASE("45 degrees either way is the mapper's full scale")
{
    CHECK_THAT(imu_midi_tilt_left_right(135.0f), WithinAbs(-45.0, 1e-4));
    CHECK_THAT(imu_midi_tilt_left_right(-135.0f), WithinAbs(45.0, 1e-4));
}

TEST_CASE("the result stays inside one turn")
{
    for (float roll = -180.0f; roll <= 180.0f; roll += 1.0f) {
        const float tilt = imu_midi_tilt_left_right(roll);
        CHECK(tilt > -180.0001f);
        CHECK(tilt <= 180.0001f);
    }
}
