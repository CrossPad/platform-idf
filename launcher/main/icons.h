#pragma once
#include <stdint.h>

/** The 96x96 icon of a kit from this image (tools/fw_icon.py bundle), an LVGL
 *  RGB565A8 image; null for a kit it does not know. heap_caps memory, the caller's. */
uint8_t *icons_large(const char *kit);
