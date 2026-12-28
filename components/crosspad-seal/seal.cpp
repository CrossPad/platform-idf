#include "crosspad_seal.h"
#include "seal_format.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "bootloader_common.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "mbedtls/gcm.h"
#include "mbedtls/platform_util.h"
#include "sdkconfig.h"

static const char* TAG = "seal";

static constexpr uint8_t kRecordVersion = 1;
static constexpr size_t kNonceLen = 12;
static constexpr size_t kTagLen = 16;
static constexpr size_t kHeadLen = 1 + kNonceLen;
static constexpr size_t kAadMax = 40;
static constexpr size_t kNvsKeyLen = 16;
static constexpr int kWipeMax = 4;
static_assert(kSealOverhead == kHeadLen + kTagLen);

/* Internal RAM: never in a PSRAM dump. Not in a core dump either (stacks only). */
static uint8_t s_key[SEAL_KEY_LEN];
static SealClass s_class = SealClass::Plain;
static std::atomic<bool> s_restarting{false};
static struct { void* p; size_t n; } s_wipe[kWipeMax];
static int s_wipeCount;

static void on_restart(void) {
    s_restarting = true;   // before the wipe: nothing writes a zeroed list back
    for (int i = 0; i < s_wipeCount; ++i) mbedtls_platform_zeroize(s_wipe[i].p, s_wipe[i].n);
    mbedtls_platform_zeroize(s_key, sizeof s_key);
}

void seal_init(void) {
#ifdef CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC
    static_assert(sizeof(seal_handoff_t) <= CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE);
    auto* h = reinterpret_cast<seal_handoff_t*>(bootloader_common_get_rtc_retain_mem()->custom);
    /* A bootloader without the gate leaves whatever the RAM powered up with. */
    if (h->magic == SEAL_HANDOFF_MAGIC && (h->cls == SEAL_CLASS_OFFICIAL || h->cls == SEAL_CLASS_OWN) &&
        h->crc == esp_rom_crc32_le(0, reinterpret_cast<const uint8_t*>(h), offsetof(seal_handoff_t, crc))) {
        memcpy(s_key, h->key, sizeof s_key);
        s_class = static_cast<SealClass>(h->cls);
    }
    mbedtls_platform_zeroize(h, sizeof *h);
#endif
    if (seal_active()) ESP_ERROR_CHECK_WITHOUT_ABORT(esp_register_shutdown_handler(on_restart));
    ESP_LOGI(TAG, "secrets: %s", seal_class_name());
}

SealClass seal_class(void) { return s_class; }

const char* seal_class_name(void) {
    switch (s_class) {
        case SealClass::Official: return "official";
        case SealClass::Own:      return "own";
        default:                  return "plain";
    }
}

void seal_wipe_on_restart(void* p, size_t n) {
    if (s_wipeCount >= kWipeMax) {
        ESP_LOGE(TAG, "no room to wipe %u B on restart", (unsigned)n);
        return;
    }
    s_wipe[s_wipeCount].p = p;
    s_wipe[s_wipeCount].n = n;
    ++s_wipeCount;
}

/* "nets" -> "nets.o" (official) / "nets.u" (own); plain keeps the name. */
static bool record_name(const char* key, char (&out)[kNvsKeyLen]) {
    if (strlen(key) > kSealKeyMax) return false;
    snprintf(out, sizeof out, "%s%s", key,
             s_class == SealClass::Official ? ".o" : s_class == SealClass::Own ? ".u" : "");
    return true;
}

/* AES-256-GCM over one record. The namespace and the record's name are
 * authenticated, so a record copied to another place does not open there. */
static bool crypt(int mode, const char* ns, const char* name, const uint8_t* nonce, const uint8_t* in, uint8_t* out,
                  size_t n, uint8_t* tag) {
    char aad[kAadMax];
    const int aadLen = snprintf(aad, sizeof aad, "%s/%s", ns, name);
    if (aadLen <= 0 || aadLen >= (int)sizeof aad) return false;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int err = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, s_key, SEAL_KEY_LEN * 8);
    if (err == 0)
        err = mode == MBEDTLS_GCM_ENCRYPT
                  ? mbedtls_gcm_crypt_and_tag(&gcm, mode, n, nonce, kNonceLen, (const uint8_t*)aad, aadLen, in, out,
                                              kTagLen, tag)
                  : mbedtls_gcm_auth_decrypt(&gcm, n, nonce, kNonceLen, (const uint8_t*)aad, aadLen, tag, kTagLen, in,
                                             out);
    mbedtls_gcm_free(&gcm);
    return err == 0;
}

esp_err_t seal_nvs_get(nvs_handle_t h, const char* ns, const char* key, void* out, size_t* len) {
    char name[kNvsKeyLen];
    if (!record_name(key, name)) return ESP_ERR_INVALID_ARG;
    if (!seal_active()) return nvs_get_blob(h, name, out, len);
    size_t n = 0;
    esp_err_t err = nvs_get_blob(h, name, nullptr, &n);
    if (err != ESP_OK) return err;
    if (n < kSealOverhead || n > kSealOverhead + kSealPlainMax) return ESP_ERR_INVALID_STATE;
    const size_t plain = n - kSealOverhead;
    if (plain > *len) return ESP_ERR_NVS_INVALID_LENGTH;
    auto* rec = static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!rec) return ESP_ERR_NO_MEM;
    err = nvs_get_blob(h, name, rec, &n);
    if (err == ESP_OK) {
        if (rec[0] == kRecordVersion &&
            crypt(MBEDTLS_GCM_DECRYPT, ns, name, rec + 1, rec + kHeadLen, static_cast<uint8_t*>(out), plain,
                  rec + kHeadLen + plain))
            *len = plain;
        else
            err = ESP_ERR_INVALID_STATE;
    }
    heap_caps_free(rec);
    return err;
}

esp_err_t seal_nvs_set(nvs_handle_t h, const char* ns, const char* key, const void* data, size_t len) {
    char name[kNvsKeyLen];
    if (!record_name(key, name) || len > kSealPlainMax) return ESP_ERR_INVALID_ARG;
    if (!seal_active()) return nvs_set_blob(h, name, data, len);
    if (s_restarting) return ESP_ERR_INVALID_STATE;
    const size_t n = len + kSealOverhead;
    auto* rec = static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!rec) return ESP_ERR_NO_MEM;
    rec[0] = kRecordVersion;
    esp_fill_random(rec + 1, kNonceLen);
    esp_err_t err = ESP_FAIL;
    if (crypt(MBEDTLS_GCM_ENCRYPT, ns, name, rec + 1, static_cast<const uint8_t*>(data), rec + kHeadLen, len,
              rec + kHeadLen + len))
        /* Again after the encryption: the wipe may have zeroed the key under it. */
        err = s_restarting ? ESP_ERR_INVALID_STATE : nvs_set_blob(h, name, rec, n);
    heap_caps_free(rec);
    return err;
}

esp_err_t seal_nvs_erase(nvs_handle_t h, const char* key) {
    char name[kNvsKeyLen];
    if (!record_name(key, name)) return ESP_ERR_INVALID_ARG;
    if (s_restarting) return ESP_ERR_INVALID_STATE;
    const esp_err_t err = nvs_erase_key(h, name);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}
