# The launcher partition exists only on the 16 MB S3 boards. src/logic.cpp and
# src/flow.cpp know no IDF: main/tests builds them on the host.
if(IDF_TARGET STREQUAL "esp32s3")
    idf_component_register(
        SRCS "src/logic.cpp" "src/flow.cpp" "src/boot_handover.cpp"
        INCLUDE_DIRS "include"
        PRIV_REQUIRES power_gate app_update bootloader_support esp_app_format esp_hw_support
                      esp_partition esp_timer hal nvs_flash spi_flash)
    # fw_image_desc.h alone, where an image names its kit: not the component.
    target_include_directories(${COMPONENT_LIB} PRIVATE "../crosspad-fw/include")
else()
    idf_component_register()
endif()
