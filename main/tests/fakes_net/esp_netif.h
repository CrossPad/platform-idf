#pragma once
#include <cstdint>
#include "esp_err.h"
struct esp_netif_t { int unused; };
struct esp_netif_config_t { int unused; };
#define ESP_NETIF_DEFAULT_WIFI_STA() {0}
struct esp_ip4_addr_t { uint32_t addr; };
struct esp_netif_ip_info_t { esp_ip4_addr_t ip, netmask, gw; };
struct ip_event_got_ip_t { esp_netif_ip_info_t ip_info; };
esp_err_t esp_netif_init();
esp_netif_t* esp_netif_new(const esp_netif_config_t* cfg);
esp_err_t esp_netif_attach_wifi_station(esp_netif_t* netif);
void esp_netif_destroy_default_wifi(void* netif);
esp_err_t esp_netif_get_ip_info(esp_netif_t* netif, esp_netif_ip_info_t* out);
