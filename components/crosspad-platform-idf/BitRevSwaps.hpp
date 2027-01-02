// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/**
 * @file BitRevSwaps.hpp
 * @brief The swap lists esp-dsp's bit reversal reads, worked out instead of
 *        linked.
 *
 * esp-dsp ships them as constants, 15.9 kB of every image. They are a few
 * hundred microseconds of arithmetic, and only a firmware that runs an FFT
 * needs them. One list per transform size: pairs of byte offsets of the
 * complex floats to swap, each pair once, a value that is its own mirror left
 * out -- the format of dsps_bit_rev_lookup_fc32().
 */

#include <cstdint>

namespace crosspad {

/// The sizes with a list. Above it an offset no longer fits 16 bits.
constexpr uint32_t kBitRevMinSize = 16;
constexpr uint32_t kBitRevMaxSize = 4096;

constexpr bool bitRevHasSwaps(uint32_t n) {
    return n >= kBitRevMinSize && n <= kBitRevMaxSize && (n & (n - 1)) == 0;
}

/// Pairs in the list of size @p n: all but the 2^ceil(bits/2) values that are
/// their own mirror, halved.
constexpr uint32_t bitRevSwapCount(uint32_t n) {
    uint32_t bits = 0;
    while ((1u << bits) < n) ++bits;
    return (n - (1u << ((bits + 1) / 2))) / 2;
}

/// Pairs in the lists of every size below @p n: where the list of @p n starts
/// in a table that has them one after another.
constexpr uint32_t bitRevSwapsBefore(uint32_t n) {
    uint32_t pairs = 0;
    for (uint32_t s = kBitRevMinSize; s < n; s <<= 1) pairs += bitRevSwapCount(s);
    return pairs;
}

/// Pairs in the table of all sizes; it takes two uint16_t for each.
constexpr uint32_t kBitRevAllSwaps = bitRevSwapsBefore(kBitRevMaxSize * 2);

/// Write the list of size @p n to @p out: 2 * bitRevSwapCount(n) values.
inline void bitRevFillSwaps(uint32_t n, uint16_t* out) {
    constexpr uint32_t kComplex = 2 * sizeof(float);
    uint32_t j = 0;   // the mirror of i, counted up from its top bit
    for (uint32_t i = 0; i < n; ++i) {
        if (i < j) {
            *out++ = static_cast<uint16_t>(i * kComplex);
            *out++ = static_cast<uint16_t>(j * kComplex);
        }
        uint32_t bit = n >> 1;
        while (bit && (j & bit)) { j ^= bit; bit >>= 1; }
        j |= bit;
    }
}

} // namespace crosspad
