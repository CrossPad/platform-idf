/* What this image says about itself (fw_image_desc.h). The kit id is no kit of
 * the catalog: a launcher is told from a firmware by its project name. */
#include "fw_image_desc.h"
#include "crosspad_s3.h"
#include "crosspad/stm32/reg_map.h"

/* The linker script places .rodata_custom_desc directly after .rodata_desc. */
const __attribute__((section(".rodata_custom_desc"), used)) fw_image_desc_t s_fw_image_desc = {
    .magic         = FW_DESC_MAGIC,
    .desc_version  = FW_DESC_VERSION,
    .board_rev     = BSP_BOARD_REV_NUM,
    .stm_proto_min = STM32_PROTO_VERSION,
    .kit_id        = "launcher",
    .assets_id     = {0},   /* it reads nothing from the assets partition */
};

const fw_image_desc_t *fw_image_desc_running(void) { return &s_fw_image_desc; }
