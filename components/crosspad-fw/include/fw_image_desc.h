#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_app_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FW_DESC_MAGIC       0x49465043u
#define FW_DESC_VERSION     1
#define FW_DESC_FILE_OFFSET 0x120
#define FW_KIT_ID_LEN       16
#define FW_ASSETS_ID_LEN    32

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t  desc_version;
    uint8_t  board_rev;
    uint16_t stm_proto_min;
    char     kit_id[FW_KIT_ID_LEN];
    uint8_t  assets_id[FW_ASSETS_ID_LEN];
} fw_image_desc_t;

/* What an image can do, right behind its fw_image_desc_t. Images from before
 * it have something else there: no flag is theirs. */
#define FW_MARK_MAGIC       0x58465043u   /* "CPFX" */
#define FW_MARK_FILE_OFFSET (FW_DESC_FILE_OFFSET + sizeof(fw_image_desc_t))
#define FW_MARK_HANDOVER    (1u << 0)     /* gives the board to the launcher at power-up (docs/subsystems/boot-handover.md) */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t flags;
} fw_image_mark_t;

static inline bool fw_image_mark_hands_over(const fw_image_mark_t *mark)
{
    return mark->magic == FW_MARK_MAGIC && (mark->flags & FW_MARK_HANDOVER) != 0;
}

/* The same of an image file; false when it cannot be read. */
bool fw_image_hands_over(const char *path);

/* The running image's own: each firmware defines it beside its descriptor. */
const fw_image_desc_t *fw_image_desc_running(void);

/* Reads both descriptions from an image file. Returns false when the file is
 * not an app image; *has_desc is false for an image built before CPFI. */
bool fw_image_desc_read_file(const char *path, esp_app_desc_t *app,
                             fw_image_desc_t *desc, bool *has_desc);

#ifdef __cplusplus
}
#endif
