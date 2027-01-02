# The launcher without a screen: what a start, a hand-over and a self-update
# need, driven from the console. Proves components/boot_handover on a board
# (docs/subsystems/boot-handover.md).
#
#   idf.py -B build_launcher build                      the launcher
#   idf.py -B build_slot -DSTUB_ROLE=slot build         a firmware for a slot
#   -DSTUB_VERSION=2                                    tells two images apart
cmake_minimum_required(VERSION 3.16)

set(STUB_ROLE "launcher" CACHE STRING "launcher or slot")
set(STUB_VERSION "1" CACHE STRING "version in the image's descriptor")
if(STUB_ROLE STREQUAL "launcher")
    set(_name CrossPadLauncherStub)   # boot_handover knows a launcher by this name
    add_compile_definitions(STUB_IS_LAUNCHER=1)
elseif(STUB_ROLE STREQUAL "slot")
    set(_name CrossPadSlotStub)
    add_compile_definitions(STUB_IS_LAUNCHER=0)
else()
    message(FATAL_ERROR "STUB_ROLE=${STUB_ROLE}: launcher or slot")
endif()
if(NOT SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")   # one per build directory, never shared
endif()
set(PROJECT_VER "stub-${STUB_VERSION}")

set(_repo "${CMAKE_CURRENT_LIST_DIR}/../..")
set(EXTRA_COMPONENT_DIRS
    "${_repo}/components/boot_handover"
    "${_repo}/components/power_gate"
    "${_repo}/components/crosspad-core"
    "${_repo}/components/bsp/crosspad"
    "${_repo}/components/stm32_hal"
    "${_repo}/components/lcd_touch_ft6x36"
    "${_repo}/components/arduino_json_file_adapter")
set(COMPONENTS main)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(${_name})
