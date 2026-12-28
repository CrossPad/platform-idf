/* The seal gate: the only code that ever touches the board's seal key.
 *
 * bootloader_load_image() has just checked the image's SHA-256 and copied it to
 * RAM; it runs next. An image with our signature gets the "official" key, any
 * other one the "own" key, both derived from the eFuse key by the HMAC
 * peripheral. Then the peripheral is fenced off until the next restart, so a
 * firmware cannot ask it for the other key.
 *
 * No image is ever refused here. A board with no seal key in eFuse gets nothing
 * and is not changed in any way. docs/subsystems/secret-storage.md */
#include <stddef.h>
#include <string.h>

#include "bootloader_common.h"
#include "bootloader_flash_priv.h"
#include "bootloader_sha.h"
#include "esp_efuse.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "esp32s3/rom/hmac.h"
#include "sdkconfig.h"
#include "seal_format.h"
#include "soc/sensitive_reg.h"
#include "soc/soc.h"
#include "uECC_verify_antifault.h"

static const char *TAG = "seal";

#define DIGEST_LEN 32

/* One core's "region" constraint: a lock, two permission words (one per world,
 * two bits an area) and twelve bounds that cut the peripheral space into eleven
 * areas. Word addresses. */
#define CORE0_REGION SENSITIVE_CORE_0_REGION_PMS_CONSTRAIN_0_REG
#define CORE1_REGION SENSITIVE_CORE_1_REGION_PMS_CONSTRAIN_0_REG
#define REGION_WORLD0(base) ((base) + 4)
#define REGION_WORLD1(base) ((base) + 8)
#define REGION_BOUND(base, i) ((base) + 12 + 4 * (i))
#define REGION_BOUNDS 12
#define REGION_ALL_ALLOWED 0x3fffffu
#define HMAC_PAGE_LEN 0x1000
/* Area i lies between bounds i and i + 1; the peripheral's page is area 0. */
#define FENCED_AREA 0x3u

extern esp_err_t __real_bootloader_load_image(const esp_partition_pos_t *part, esp_image_metadata_t *data);
extern const uint8_t *seal_release_key(int i);

static bool image_is_official(const esp_partition_pos_t *part, const esp_image_metadata_t *data)
{
    seal_trailer_t t;
    if (!data->image.hash_appended || data->image_len > part->size || part->size - data->image_len < sizeof(t)) {
        return false;
    }
    if (bootloader_flash_read(data->start_addr + data->image_len, &t, sizeof(t), true) != ESP_OK ||
        t.magic != SEAL_TRAILER_MAGIC || t.version != SEAL_TRAILER_VERSION) {
        return false;
    }
    uint8_t digest[DIGEST_LEN];
    bootloader_sha256_handle_t sha = bootloader_sha256_start();
    if (!sha) {
        return false;
    }
    bootloader_sha256_data(sha, SEAL_IMAGE_DOMAIN, SEAL_IMAGE_DOMAIN_LEN);
    bootloader_sha256_data(sha, data->image_digest, DIGEST_LEN);
    bootloader_sha256_finish(sha, digest);
    const uint8_t *key;
    for (int i = 0; (key = seal_release_key(i)) != NULL; i++) {
        uint8_t verified[DIGEST_LEN] = {0};
        if (uECC_verify_antifault(key, digest, DIGEST_LEN, t.sig, uECC_secp256r1(), verified) == 1 &&
            memcmp(verified, digest, DIGEST_LEN) == 0) {
            return true;
        }
    }
    return false;
}

static void fence_hmac(uint32_t base)
{
    REG_WRITE(REGION_BOUND(base, 0), DR_REG_HMAC_BASE >> 2);
    for (int i = 1; i < REGION_BOUNDS; i++) {
        REG_WRITE(REGION_BOUND(base, i), (DR_REG_HMAC_BASE + HMAC_PAGE_LEN) >> 2);
    }
    REG_WRITE(REGION_WORLD0(base), REGION_ALL_ALLOWED & ~FENCED_AREA);
    REG_WRITE(REGION_WORLD1(base), REGION_ALL_ALLOWED & ~FENCED_AREA);
    REG_WRITE(base, 1);
}

static void seal_gate(const esp_partition_pos_t *part, const esp_image_metadata_t *data)
{
    /* After a power-on the block is not valid, and the bootloader would clear all
     * of it, our part included, once the image is loaded. Make it valid first: by
     * counting the boot, because IDF takes an all-zero block for an invalid one. */
    if (!bootloader_common_get_rtc_retain_mem_partition()) {
        bootloader_common_update_rtc_retain_mem(NULL, true);
    }
    seal_handoff_t *out = (seal_handoff_t *)bootloader_common_get_rtc_retain_mem()->custom;
    memset(out, 0, sizeof(*out));

    esp_efuse_block_t block;
    if (!esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_HMAC_UP, &block)) {
        return;
    }
    if (!esp_efuse_get_key_dis_read(block)) {
        ESP_LOGE(TAG, "the seal key is readable, not used");
        return;
    }
    const bool official = image_is_official(part, data);
    const char *label = official ? SEAL_KDF_OFFICIAL : SEAL_KDF_OWN;
    ets_hmac_enable();
    const int err = ets_hmac_calculate_message((ets_efuse_block_t)block, label, strlen(label), out->key);
    ets_hmac_disable();
    fence_hmac(CORE0_REGION);
    fence_hmac(CORE1_REGION);
    if (err != 0) {
        memset(out, 0, sizeof(*out));
        ESP_LOGE(TAG, "no key: HMAC error %d", err);
        return;
    }
    out->magic = SEAL_HANDOFF_MAGIC;
    out->cls = official ? SEAL_CLASS_OFFICIAL : SEAL_CLASS_OWN;
    out->crc = esp_rom_crc32_le(0, (const uint8_t *)out, offsetof(seal_handoff_t, crc));
}

esp_err_t __wrap_bootloader_load_image(const esp_partition_pos_t *part, esp_image_metadata_t *data)
{
    const esp_err_t err = __real_bootloader_load_image(part, data);
    if (err == ESP_OK) {
        seal_gate(part, data);
    }
    return err;
}
