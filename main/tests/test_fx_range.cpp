// Host tests for the ranged-read length of ASSETS_DUMP (main/include/fx_range.h).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>

#include "fx_range.h"

namespace {
const uint32_t kPart = 0x400000;   // the assets partition, 4 MB
}

TEST_CASE("a length of 0 reads to the end")
{
    CHECK(fx_read_len(0, 0, kPart) == kPart);
    CHECK(fx_read_len(4096, 0, kPart) == kPart - 4096);
}

TEST_CASE("a read inside the partition keeps its length")
{
    CHECK(fx_read_len(0, 4096, kPart) == 4096);
    CHECK(fx_read_len(kPart - 4096, 4096, kPart) == 4096);
    CHECK(fx_read_len(0, kPart, kPart) == kPart);
}

TEST_CASE("a read past the end is cut at the end")
{
    CHECK(fx_read_len(kPart - 100, 4096, kPart) == 100);
    CHECK(fx_read_len(1, kPart, kPart) == kPart - 1);
}

TEST_CASE("a length that wraps off + len in 32 bits is still cut at the end")
{
    // 1 + 0xFFFFFFFF == 0 in uint32_t: the old check let this through and
    // the board announced FS_DATA 4294967295.
    CHECK(fx_read_len(1, UINT32_MAX, kPart) == kPart - 1);
    CHECK(fx_read_len(4096, UINT32_MAX - 4095, kPart) == kPart - 4096);
    CHECK(fx_read_len(kPart - 1, UINT32_MAX, kPart) == 1);
}

TEST_CASE("an offset at or past the end reads nothing")
{
    CHECK(fx_read_len(kPart, 1, kPart) == 0);
    CHECK(fx_read_len(UINT32_MAX, UINT32_MAX, kPart) == 0);
}
