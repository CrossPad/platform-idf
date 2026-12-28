# Built into the bootloader only. Decides, once an image has passed its
# integrity check and before it runs, which seal key it gets
# (docs/subsystems/secret-storage.md).
if(NOT IDF_TARGET STREQUAL "esp32s3")
    idf_component_register()
    return()
endif()

idf_component_register(
    SRCS "seal_gate.c" "seal_keys.cpp"
    PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/crosspad-seal/include"
                      "${CMAKE_CURRENT_LIST_DIR}/../../main"
    PRIV_REQUIRES bootloader_support efuse esp_hw_support esp_rom hal micro-ecc soc spi_flash)
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=bootloader_load_image" "-u __wrap_bootloader_load_image")
