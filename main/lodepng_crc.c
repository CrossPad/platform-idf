// SPDX-License-Identifier: GPL-3.0-or-later
/* The checksum of a PNG's chunks, from the chip's ROM. lodepng's own takes
 * 8 kB of tables, which are left out with LODEPNG_NO_COMPILE_CRC
 * (CMakeLists.txt); the header names this function as the one to supply then. */
#include "lvgl.h"
#include "src/libs/lodepng/lodepng.h"

#include "esp_rom_crc.h"

unsigned lodepng_crc32(const unsigned char *buf, size_t len)
{
    return esp_rom_crc32_le(0, buf, len);
}
