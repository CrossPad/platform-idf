#pragma once
#include <cstdint>
#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#define ESP_ERR_WIFI_STATE 0x3006

enum wifi_auth_mode_t {
    WIFI_AUTH_OPEN, WIFI_AUTH_WEP, WIFI_AUTH_WPA_PSK, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK,
    WIFI_AUTH_WPA2_ENTERPRISE, WIFI_AUTH_WPA3_PSK, WIFI_AUTH_WPA2_WPA3_PSK, WIFI_AUTH_OWE,
};
enum {
    WIFI_REASON_AUTH_EXPIRE = 2, WIFI_REASON_ASSOC_LEAVE = 8, WIFI_REASON_MIC_FAILURE = 14,
    WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT = 15, WIFI_REASON_STA_LEAVING = 36, WIFI_REASON_BEACON_TIMEOUT = 200,
    WIFI_REASON_NO_AP_FOUND = 201, WIFI_REASON_AUTH_FAIL = 202, WIFI_REASON_HANDSHAKE_TIMEOUT = 204,
    WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY = 210, WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD = 211,
    WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD = 212,
};
enum wifi_storage_t { WIFI_STORAGE_RAM };
enum wifi_mode_t { WIFI_MODE_STA };
enum wifi_interface_t { WIFI_IF_STA };

struct wifi_event_sta_disconnected_t { uint8_t reason; };
struct wifi_init_config_t { int nvs_enable; };
#define WIFI_INIT_CONFIG_DEFAULT() {1}
struct wifi_config_t {
    struct {
        uint8_t ssid[32];
        uint8_t password[64];
        struct { wifi_auth_mode_t authmode; } threshold;
        struct { bool capable; } pmf_cfg;
    } sta;
};
struct wifi_ap_record_t { uint8_t ssid[33]; int8_t rssi; wifi_auth_mode_t authmode; };
struct wifi_scan_config_t { int unused; };

esp_err_t esp_wifi_init(const wifi_init_config_t* cfg);
esp_err_t esp_wifi_deinit();
esp_err_t esp_wifi_start();
esp_err_t esp_wifi_stop();
esp_err_t esp_wifi_connect();
esp_err_t esp_wifi_disconnect();
esp_err_t esp_wifi_set_config(wifi_interface_t iface, wifi_config_t* cfg);
esp_err_t esp_wifi_set_storage(wifi_storage_t storage);
esp_err_t esp_wifi_set_mode(wifi_mode_t mode);
esp_err_t esp_wifi_set_default_wifi_sta_handlers();
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t* cfg, bool block);
esp_err_t esp_wifi_scan_get_ap_num(uint16_t* n);
esp_err_t esp_wifi_scan_get_ap_records(uint16_t* n, wifi_ap_record_t* out);
esp_err_t esp_wifi_clear_ap_list();
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t* out);
