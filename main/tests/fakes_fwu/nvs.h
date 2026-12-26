/* A board whose updater settings were never written; writes go nowhere. */
#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"
typedef int nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
inline esp_err_t nvs_open(const char*, nvs_open_mode_t mode, nvs_handle_t* h) {
    *h = 1;
    return mode == NVS_READONLY ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
inline void nvs_close(nvs_handle_t) {}
inline esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
inline esp_err_t nvs_erase_all(nvs_handle_t) { return ESP_OK; }
inline esp_err_t nvs_erase_key(nvs_handle_t, const char*) { return ESP_OK; }
inline esp_err_t nvs_set_str(nvs_handle_t, const char*, const char*) { return ESP_OK; }
inline esp_err_t nvs_set_i64(nvs_handle_t, const char*, int64_t) { return ESP_OK; }
inline esp_err_t nvs_set_u8(nvs_handle_t, const char*, uint8_t) { return ESP_OK; }
inline esp_err_t nvs_get_str(nvs_handle_t, const char*, char*, size_t*) { return ESP_ERR_NVS_NOT_FOUND; }
inline esp_err_t nvs_get_i64(nvs_handle_t, const char*, int64_t*) { return ESP_ERR_NVS_NOT_FOUND; }
inline esp_err_t nvs_get_u8(nvs_handle_t, const char*, uint8_t*) { return ESP_ERR_NVS_NOT_FOUND; }
