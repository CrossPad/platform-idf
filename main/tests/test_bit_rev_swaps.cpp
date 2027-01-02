// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "BitRevSwaps.hpp"

using namespace crosspad;

namespace {

uint32_t mirror(uint32_t i, uint32_t n) {
    uint32_t r = 0;
    for (uint32_t bit = 1; bit < n; bit <<= 1, i >>= 1) r = (r << 1) | (i & 1);
    return r;
}

} // namespace

TEST_CASE("the swap lists put every value at its mirrored place", "[fft]") {
    for (uint32_t n = kBitRevMinSize; n <= kBitRevMaxSize; n <<= 1) {
        CAPTURE(n);
        REQUIRE(bitRevHasSwaps(n));
        const uint32_t pairs = bitRevSwapCount(n);
        std::vector<uint16_t> list(2 * pairs);   // exact: ASan sees one more
        bitRevFillSwaps(n, list.data());

        std::vector<uint32_t> v(n);
        for (uint32_t i = 0; i < n; ++i) v[i] = i;
        for (uint32_t p = 0; p < pairs; ++p) {
            REQUIRE(list[2 * p] % 8 == 0);
            REQUIRE(list[2 * p + 1] % 8 == 0);
            std::swap(v.at(list[2 * p] / 8), v.at(list[2 * p + 1] / 8));
        }
        for (uint32_t i = 0; i < n; ++i) REQUIRE(v[i] == mirror(i, n));
    }
}

TEST_CASE("the smallest list is esp-dsp's own", "[fft]") {
    // bitrev2r_table_16_fc32
    const std::vector<uint16_t> want{8, 64, 16, 32, 24, 96, 40, 80, 56, 112, 88, 104};
    REQUIRE(2 * bitRevSwapCount(16) == want.size());
    std::vector<uint16_t> got(want.size());
    bitRevFillSwaps(16, got.data());
    REQUIRE(got == want);
}

TEST_CASE("the lists lie one after another", "[fft]") {
    REQUIRE(bitRevSwapsBefore(16) == 0);
    for (uint32_t n = kBitRevMinSize; n <= kBitRevMaxSize; n <<= 1)
        REQUIRE(bitRevSwapsBefore(n * 2) == bitRevSwapsBefore(n) + bitRevSwapCount(n));
    REQUIRE(kBitRevAllSwaps * 2 * sizeof(uint16_t) == 15864);
    REQUIRE_FALSE(bitRevHasSwaps(8));
    REQUIRE_FALSE(bitRevHasSwaps(48));
    REQUIRE_FALSE(bitRevHasSwaps(8192));
}
