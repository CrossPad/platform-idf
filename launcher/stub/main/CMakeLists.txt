if(STUB_ROLE STREQUAL "slot")
    set(_src "slot_main.cpp")
else()
    set(_src "launcher_main.cpp")
endif()
idf_component_register(
    SRCS "stub_common.cpp" ${_src}
    INCLUDE_DIRS "."
    PRIV_REQUIRES boot_handover power_gate stm32_hal crosspad
                  app_update driver esp_app_format esp_partition esp_timer nvs_flash)
