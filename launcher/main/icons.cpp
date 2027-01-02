#include "icons.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "miniz.h"

#include "crosspad/fw/FwCatalog.hpp"
#include "crosspad-gui/fw/fw_icons.h"

extern const uint8_t kIcons[] asm("_binary_large_icons_bin_start");

namespace {
constexpr size_t kFwLargeIconBytes =
    crosspad::kFwIconHeaderBytes + kFwIconLargeSide * kFwIconLargeSide * 3;

struct __attribute__((packed)) Entry {
    char kit[16];
    uint32_t at, len;
};
}  // namespace

uint8_t *icons_large(const char *kit)
{
    uint32_t count;
    memcpy(&count, kIcons, sizeof(count));
    for (uint32_t i = 0; i < count; ++i) {
        Entry e;
        memcpy(&e, kIcons + sizeof(count) + i * sizeof(e), sizeof(e));
        if (strncmp(e.kit, kit, sizeof(e.kit)) != 0) continue;
        auto *out = static_cast<uint8_t *>(heap_caps_malloc(kFwLargeIconBytes, MALLOC_CAP_SPIRAM));
        /* 11 kB of tables: not for a task's stack. */
        auto *inflator = static_cast<tinfl_decompressor *>(heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM));
        bool ok = false;
        if (out && inflator) {
            tinfl_init(inflator);
            size_t in = e.len, n = kFwLargeIconBytes;
            ok = tinfl_decompress(inflator, kIcons + e.at, &in, out, out, &n,
                                  TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) ==
                     TINFL_STATUS_DONE && n == kFwLargeIconBytes;
        }
        heap_caps_free(inflator);
        if (ok) return out;
        heap_caps_free(out);
        return nullptr;
    }
    return nullptr;
}
