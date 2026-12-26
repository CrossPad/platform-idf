#include "fw_image_desc.h"
#include "crosspad_s3.h"
#include "crosspad/stm32/reg_map.h"
#include "assets_id.h"

#ifndef CROSSPAD_FW_KIT_ID
#define CROSSPAD_FW_KIT_ID "full"
#endif

/* The linker script places .rodata_custom_desc directly after .rodata_desc.
 * One variable: the mark is found by its place behind the descriptor. */
const __attribute__((section(".rodata_custom_desc"), used)) struct __attribute__((packed)) {
    fw_image_desc_t desc;
#if CROSSPAD_LAUNCHER_HANDOVER
    fw_image_mark_t mark;
#endif
} s_fw_image_desc = {
    .desc = {
        .magic         = FW_DESC_MAGIC,
        .desc_version  = FW_DESC_VERSION,
        .board_rev     = BSP_BOARD_REV_NUM,
        .stm_proto_min = STM32_PROTO_VERSION,
        .kit_id        = CROSSPAD_FW_KIT_ID,
        .assets_id     = FW_ASSETS_ID_BYTES,
    },
#if CROSSPAD_LAUNCHER_HANDOVER
    .mark = { .magic = FW_MARK_MAGIC, .flags = FW_MARK_HANDOVER },
#endif
};

const fw_image_desc_t *fw_image_desc_running(void) { return &s_fw_image_desc.desc; }
