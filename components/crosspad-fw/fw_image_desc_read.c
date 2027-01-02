#include "fw_image_desc.h"
#include <stdio.h>
#include "esp_app_format.h"

#define APP_DESC_FILE_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

_Static_assert(APP_DESC_FILE_OFFSET + sizeof(esp_app_desc_t) == FW_DESC_FILE_OFFSET,
               "CPFI must follow esp_app_desc_t");

bool fw_image_desc_read_file(const char *path, esp_app_desc_t *app,
                             fw_image_desc_t *desc, bool *has_desc)
{
    FILE *f = fopen(path, "rb");
    if (!f) { *has_desc = false; return false; }
    bool ok = fseek(f, APP_DESC_FILE_OFFSET, SEEK_SET) == 0 &&
              fread(app, sizeof(*app), 1, f) == 1 &&
              app->magic_word == ESP_APP_DESC_MAGIC_WORD;
    *has_desc = ok && fread(desc, sizeof(*desc), 1, f) == 1 &&
                desc->magic == FW_DESC_MAGIC && desc->desc_version == FW_DESC_VERSION;
    fclose(f);
    return ok;
}
