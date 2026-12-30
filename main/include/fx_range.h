#pragma once
/* Length of a ranged read over CDC (ASSETS_DUMP <off> <len>), header-only so
 * the host tests in main/tests/ run it. */
#include <stdint.h>

/* How many bytes a read of <want> bytes at <off> gets out of <size>: want 0
 * means "to the end", a read past the end is cut at the end. The caller has
 * refused off >= size already; this answers 0 for it all the same. Written
 * without off + want, which wraps in 32 bits for a length near UINT32_MAX and
 * then passes the check unclamped. */
static inline uint32_t fx_read_len(uint32_t off, uint32_t want, uint32_t size)
{
    if (off >= size) return 0;
    const uint32_t room = size - off;
    return (want == 0 || want > room) ? room : want;
}
