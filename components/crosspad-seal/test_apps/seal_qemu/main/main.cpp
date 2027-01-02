/* The firmware of the seal test: the same binary sits in both slots, signed in
 * one of them, and starts the other one a few times. What it prints is judged
 * by run.py. */
#include <cstdio>
#include <cstring>

#include "crosspad_seal.h"
#include "esp_attr.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"

static constexpr char kNs[] = "wifi";
static constexpr char kKey[] = "nets";
static constexpr int kBoots = 5;
static constexpr char kLeft[] = "in RAM";

/* Not cleared at start: what the firmware before this one left behind. */
static __NOINIT_ATTR char s_left[16];

static const char* read_record(nvs_handle_t h, char* out, size_t cap) {
    size_t len = cap - 1;
    const esp_err_t err = seal_nvs_get(h, kNs, kKey, out, &len);
    if (err != ESP_OK) return esp_err_to_name(err);
    out[len] = '\0';
    return out;
}

extern "C" void app_main(void) {
    const bool left = memcmp(s_left, kLeft, sizeof kLeft) == 0;
    seal_init();
    ESP_ERROR_CHECK(nvs_flash_init());
    nvs_handle_t h;
    ESP_ERROR_CHECK(nvs_open(kNs, NVS_READWRITE, &h));
    int32_t boot = 0;
    nvs_get_i32(h, "boot", &boot);
    const esp_partition_t* run = esp_ota_get_running_partition();
    const char* cls = seal_class_name();
    char rec[64];
    printf("\nT boot=%d slot=%s class=%s left=%d record=%s\n", (int)boot, run->label, cls, left,
           read_record(h, rec, sizeof rec));

    char mine[32];
    snprintf(mine, sizeof mine, "written-by-%s", cls);
    if (strcmp(rec, mine) != 0) ESP_ERROR_CHECK(seal_nvs_set(h, kNs, kKey, mine, strlen(mine)));

    /* The other class's record put in place of this one's must not open. */
    if (seal_active()) {
        const bool official = seal_class() == SealClass::Official;
        uint8_t other[128], own[128];
        size_t n = sizeof other, m = sizeof own;
        if (nvs_get_blob(h, official ? "nets.u" : "nets.o", other, &n) == ESP_OK &&
            nvs_get_blob(h, official ? "nets.o" : "nets.u", own, &m) == ESP_OK) {
            ESP_ERROR_CHECK(nvs_set_blob(h, official ? "nets.o" : "nets.u", other, n));
            printf("T foreign=%s\n", read_record(h, rec, sizeof rec));
            ESP_ERROR_CHECK(nvs_set_blob(h, official ? "nets.o" : "nets.u", own, m));
        }
    }
    ESP_ERROR_CHECK(nvs_set_i32(h, "boot", boot + 1));
    ESP_ERROR_CHECK(nvs_commit(h));
    if (boot + 1 >= kBoots) {
        printf("T done\n");
        return;
    }
    strcpy(s_left, kLeft);
    seal_wipe_on_restart(s_left, sizeof s_left);
    ESP_ERROR_CHECK(esp_ota_set_boot_partition(esp_ota_get_next_update_partition(nullptr)));
    esp_restart();
}
