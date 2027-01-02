# The launcher: the firmware in the `launcher` partition, which gets the board
# at power-up and starts the one in a slot (docs/subsystems/boot-handover.md).
# Its own project, because main/ is one firmware with audio, sampler and BLE in
# every line of app_main; the parts both need are components.
#
#   cd launcher && idf.py -B build_launcher build
cmake_minimum_required(VERSION 3.16)

if(NOT SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")   # sdkconfig.defaults is the only one kept
endif()

set(_repo "${CMAKE_CURRENT_LIST_DIR}/..")
set(EXTRA_COMPONENT_DIRS
    "${_repo}/components/boot_handover"
    "${_repo}/components/power_gate"
    "${_repo}/components/crosspad-core"
    "${_repo}/components/crosspad-fw"
    "${_repo}/components/crosspad-gui"
    "${_repo}/components/crosspad-net"
    "${_repo}/components/crosspad-platform-base"
    "${_repo}/components/crosspad-seal"
    "${_repo}/components/bsp/crosspad"
    "${_repo}/components/stm32_hal"
    "${_repo}/components/lcd_touch_ft6x36"
    "${_repo}/components/arduino_json_file_adapter"
    "${_repo}/components/arduino_midi_library")
set(COMPONENTS main)

add_compile_options(-DUSE_LVGL -fno-ipa-sra)   # as in ../CMakeLists.txt

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The kits' name: a firmware installs no package of another project. What tells
# a launcher from a firmware is the kit id in launcher/main/image_desc.c.
project(CrossPad)
