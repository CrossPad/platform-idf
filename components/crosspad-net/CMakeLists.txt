# Wi-Fi on demand for every CrossPad firmware, the launcher too: the link, the
# saved networks and the Wi-Fi page. What it asks of the firmware is
# include/net_host.h; accounts, remote management and network mode are not here.
idf_component_register(
    SRCS "wifi_link.cpp" "wifi_creds.cpp" "wifi_page.cpp"
    INCLUDE_DIRS "include"
    REQUIRES crosspad-core
    PRIV_REQUIRES crosspad-gui crosspad-seal esp_event esp_netif esp_timer esp_wifi lvgl__lvgl nvs_flash)
# The firmware's archive is scanned before this one, and nothing in it asks for
# its own net_host: taken from the start of the link.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u net_host")
