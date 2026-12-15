# TinyUSB, upstream master, vendored: device and host on the S3's one OTG port.
idf_build_get_property(target IDF_TARGET)
if(${target} STREQUAL "esp32s3")
    set(tusb_mcu "OPT_MCU_ESP32S3")
elseif(${target} STREQUAL "esp32s2")
    set(tusb_mcu "OPT_MCU_ESP32S2")
elseif(${target} STREQUAL "esp32p4")
    set(tusb_mcu "OPT_MCU_ESP32P4")
endif()

idf_component_register(
    SRCS
        "src/tusb.c"
        "src/common/tusb_fifo.c"
        "src/device/usbd.c"
        "src/class/cdc/cdc_device.c"
        "src/class/midi/midi_device.c"
        "src/class/msc/msc_device.c"
        "src/class/audio/audio_device.c"
        "src/class/hid/hid_device.c"
        "src/class/vendor/vendor_device.c"
        "src/host/usbh.c"
        "src/host/hub.c"
        "src/class/cdc/cdc_host.c"
        "src/class/midi/midi_host.c"
        "src/class/audio/audio_host.c"
        "src/class/hid/hid_host.c"
        "src/portable/synopsys/dwc2/dcd_dwc2.c"
        "src/portable/synopsys/dwc2/hcd_dwc2.c"
        "src/portable/synopsys/dwc2/dwc2_common.c"
    INCLUDE_DIRS "src"
    PRIV_INCLUDE_DIRS "src/device"
    REQUIRES freertos
    PRIV_REQUIRES esp_mm)

target_compile_options(${COMPONENT_LIB} PUBLIC "-DCFG_TUSB_MCU=${tusb_mcu}")
set_source_files_properties("src/device/usbd.c" PROPERTIES COMPILE_FLAGS "-Wno-type-limits")
