# Firmware on the board for every CrossPad firmware, the launcher too: the
# card's library, the catalog, downloads, the two slots and the service behind
# crosspad-gui's Firmware views. What it asks of the firmware is
# include/fw_host.h; the assets partition, the overlay and the CDC verbs are
# not here.
idf_component_register(
    SRCS "fw_catalog.cpp" "fw_download.cpp" "fw_gc.cpp" "fw_http.cpp" "fw_image_desc_read.c"
         "fw_image_mark.cpp" "fw_library.cpp" "fw_slots.cpp" "fw_store_files.cpp" "fw_ui_state.cpp" "fw_updater.cpp"
         "fw_verify.cpp" "fw_view_data.cpp" "fw_view_service.cpp"
    INCLUDE_DIRS "include"
    REQUIRES crosspad-core crosspad-gui bblanchon__ArduinoJson esp_app_format esp_timer
    PRIV_REQUIRES crosspad crosspad-net crosspad-platform-base stm32_hal
                  app_update bootloader_support esp-tls esp_hw_support esp_http_client esp_partition
                  fatfs hal lvgl__lvgl mbedtls nvs_flash soc)
# The firmware's archive is scanned before this one, and nothing in it asks for
# its own fw_host and fw_image_desc_running(): taken from the start of the link.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u fw_host" "-u fw_image_desc_running")
