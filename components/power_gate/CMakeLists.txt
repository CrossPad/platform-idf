# The STM32 owns the power button and the rails only on the S3 boards.
if(IDF_TARGET STREQUAL "esp32s3")
    idf_component_register(
        SRCS "power_gate.cpp"
        INCLUDE_DIRS "include"
        PRIV_REQUIRES stm32_hal crosspad nvs_flash driver esp_hw_support esp_timer ulp)
else()
    idf_component_register()
endif()
