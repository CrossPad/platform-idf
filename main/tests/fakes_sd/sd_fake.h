// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for what components/bsp/crosspad/bsp_sdmmc.c takes from ESP-IDF.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;
#define ESP_OK          0
#define ESP_FAIL        (-1)
#define ESP_ERR_NO_MEM  0x101
#define ESP_ERR_TIMEOUT 0x107
static inline const char *esp_err_to_name(esp_err_t e) { return e == ESP_FAIL ? "ESP_FAIL" : "other"; }

#define ESP_LOG_NONE 0
#define ESP_LOG_WARN 2
#define ESP_LOG_INFO 3
static inline void esp_log_level_set(const char *tag, int level) { (void)tag; (void)level; }
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))

#define pdMS_TO_TICKS(ms) (ms)
static inline void vTaskDelay(uint32_t ticks) { (void)ticks; }

typedef struct {
    int slot, max_freq_khz, flags;
    esp_err_t (*init)(void);
} sdmmc_host_t;
typedef struct { int cd, wp, cmd, clk, d0, d1, d2, d3, width, flags; } sdmmc_slot_config_t;
typedef struct { int unused; } sdspi_device_config_t;
typedef struct {
    int log_bus_width, real_freq_khz;
    struct { int capacity, sector_size; } csd;
} sdmmc_card_t;
typedef struct {
    bool format_if_mount_failed;
    int max_files;
    size_t allocation_unit_size;
} esp_vfs_fat_sdmmc_mount_config_t;

#define SDMMC_HOST_SLOT_0        0
#define SDMMC_HOST_FLAG_4BIT     2
#define SDMMC_HOST_DEFAULT()     { 0 }
#define SDMMC_FREQ_DEFAULT       20000
#define SDMMC_SLOT_NO_CD         (-1)
#define SDMMC_SLOT_NO_WP         (-1)
#define SDMMC_SLOT_FLAG_INTERNAL_PULLUP 1
#define CONFIG_BSP_SD_MOUNT_POINT "/sdcard"
#define BSP_CONFIG_NO_GRAPHIC_LIB 1
#define BSP_SD_CMD 7
#define BSP_SD_CLK 6
#define BSP_SD_D0  5
#define BSP_SD_D1  4
#define BSP_SD_D2  16
#define BSP_SD_D3  15
#define BSP_SD_WIDTH 4

/* The test answers these. */
esp_err_t esp_vfs_fat_sdmmc_mount(const char *base, const sdmmc_host_t *host, const void *slot,
                                  const esp_vfs_fat_sdmmc_mount_config_t *cfg, sdmmc_card_t **out);
esp_err_t esp_vfs_fat_sdcard_unmount(const char *base, sdmmc_card_t *card);
esp_err_t sdmmc_host_init_slot(int slot, const sdmmc_slot_config_t *cfg);
esp_err_t sdmmc_card_init(const sdmmc_host_t *host, sdmmc_card_t *card);
esp_err_t sdmmc_host_deinit(void);

#ifdef __cplusplus
}
#endif
