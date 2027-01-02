idf_component_register(
    SRCS "seal.cpp"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash
    PRIV_REQUIRES bootloader_support esp_hw_support esp_rom esp_system mbedtls)
