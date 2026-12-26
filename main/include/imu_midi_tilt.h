#pragma once

/**
 * @file imu_midi_tilt.h
 * @brief The left/right tilt Motion MIDI maps, measured from a board lying face up.
 *
 * The motion sensor is mounted upside down, so the fused roll reads ±180° on a
 * board lying face up and flips sign as the board rocks through flat. Fed to
 * the mapper as it is, a flat board sat at the end of the controller's range
 * and jumped between both ends. Turned by half a circle, flat is 0° and the
 * angle runs through it without a step.
 */

#ifdef __cplusplus
extern "C" {
#endif

static inline float imu_midi_tilt_left_right(float fused_roll_deg)
{
    float a = fused_roll_deg - 180.0f;
    while (a > 180.0f) a -= 360.0f;
    while (a <= -180.0f) a += 360.0f;
    return a;
}

#ifdef __cplusplus
}
#endif
