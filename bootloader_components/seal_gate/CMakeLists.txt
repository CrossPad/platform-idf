# Built into the bootloader only. Decides, once an image has passed its
# integrity check and before it runs, which seal key it gets
# (docs/subsystems/secret-storage.md).
if(NOT IDF_TARGET STREQUAL "esp32s3")
    idf_component_register()
    return()
endif()

# Where fw_sign_pubkey.h lives, from this directory; the emulator test reads this line too.
set(release_key_dir "../../components/crosspad-fw")

idf_component_register(
    SRCS "seal_gate.c" "seal_keys.cpp"
    PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/crosspad-seal/include"
                      "${CMAKE_CURRENT_LIST_DIR}/${release_key_dir}"
    PRIV_REQUIRES bootloader_support efuse esp_hw_support esp_rom hal micro-ecc soc spi_flash)
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=bootloader_load_image" "-u __wrap_bootloader_load_image")
