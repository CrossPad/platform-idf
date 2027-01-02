# ── Host tests for the board's CDC text (main/hil_text.cpp) ──
# The exact lines crosspad-hil parses, pinned without a board:
#   cmake -S main/tests -B main/tests/build && cmake --build main/tests/build
#   ctest --test-dir main/tests/build --output-on-failure

cmake_minimum_required(VERSION 3.14)
project(crosspad-hil-text-tests C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.0
)
FetchContent_MakeAvailable(Catch2)
# For crosspad-core's sources and headers that parse JSON.
FetchContent_Declare(
    ArduinoJson
    GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
    GIT_TAG        v7.3.0
)
FetchContent_MakeAvailable(ArduinoJson)

set(MAIN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(CORE_DIR ${MAIN_DIR}/../components/crosspad-core)
set(PLATFORM_DIR ${MAIN_DIR}/../components/crosspad-platform-base)
set(FW_DIR ${MAIN_DIR}/../components/crosspad-fw)
set(NET_DIR ${MAIN_DIR}/../components/crosspad-net)

add_executable(hil_text_tests
    test_hil_text.cpp
    ${MAIN_DIR}/hil_text.cpp
)
target_include_directories(hil_text_tests PRIVATE
    ${MAIN_DIR}/include
    ${CORE_DIR}/include
)
target_link_libraries(hil_text_tests PRIVATE Catch2::Catch2WithMain)
# The firmware's link options, read by the test that compares the --wrap
# list with the counters of WRAP_STATS (main/include/wrap_stats.h).
target_compile_definitions(hil_text_tests PRIVATE MAIN_CMAKELISTS="${MAIN_DIR}/CMakeLists.txt")

# The formatters write into fixed buffers on the board: every test runs
# under AddressSanitizer, so an append past a buffer fails here, not there.
if(NOT MSVC)
    target_compile_options(hil_text_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(hil_text_tests PRIVATE -fsanitize=address,undefined)
endif()

# The display-lock forwarder (main/lv_async_safe.cpp) over host stand-ins
# for FreeRTOS, esp_lvgl_port and LVGL (fakes/).
add_executable(lv_async_safe_tests
    test_lv_async_safe.cpp
    ${MAIN_DIR}/lv_async_safe.cpp
    fakes/fake_idf.cpp
)
target_include_directories(lv_async_safe_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
    ${MAIN_DIR}/include
)
target_link_libraries(lv_async_safe_tests PRIVATE Catch2::Catch2WithMain)

# Motion MIDI's left/right tilt, measured from a board lying face up.
add_executable(imu_midi_tilt_tests test_imu_midi_tilt.cpp)
target_include_directories(imu_midi_tilt_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(imu_midi_tilt_tests PRIVATE Catch2::Catch2WithMain)

# The MIDI library's parser as the board has it, header-only.
add_executable(midi_parser_tests test_midi_parser.cpp)
target_include_directories(midi_parser_tests SYSTEM PRIVATE ${MAIN_DIR}/../components/arduino_midi_library/src)
target_link_libraries(midi_parser_tests PRIVATE Catch2::Catch2WithMain)

# USB MIDI out (components/midi_esp_tinyusb_transport) over the MIDI class of
# the vendored TinyUSB, with a task switch at every memory access of the two.
set(USB_MIDI_DIR ${MAIN_DIR}/../components/midi_esp_tinyusb_transport)
set(TINYUSB_DIR ${MAIN_DIR}/../components/tinyusb/src)
if(NOT MSVC)
    add_executable(usb_midi_wedge_tests
        test_usb_midi_wedge.cpp
        ${USB_MIDI_DIR}/midi_esp_tinyusb_transport.cpp
        ${MAIN_DIR}/usb_host_midi.cpp
        ${TINYUSB_DIR}/class/midi/midi_device.c
        ${TINYUSB_DIR}/common/tusb_fifo.c
        ${TINYUSB_DIR}/tusb.c
        fakes/fake_idf.cpp
    )
    # The sanitizer's calls, not its runtime: the test defines them.
    set_source_files_properties(
        ${TINYUSB_DIR}/class/midi/midi_device.c
        ${TINYUSB_DIR}/common/tusb_fifo.c
        ${TINYUSB_DIR}/tusb.c
        PROPERTIES COMPILE_OPTIONS "-fsanitize=thread")
    set_source_files_properties(${MAIN_DIR}/usb_host_midi.cpp PROPERTIES COMPILE_OPTIONS "-include;host_midi.h")
    target_include_directories(usb_midi_wedge_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tinyusb
        ${TINYUSB_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/fakes
        ${USB_MIDI_DIR}/include
        ${MAIN_DIR}/include
    )
    target_include_directories(usb_midi_wedge_tests SYSTEM PRIVATE ${MAIN_DIR}/../components/arduino_midi_library/src)
    target_link_libraries(usb_midi_wedge_tests PRIVATE Catch2::Catch2WithMain)
endif()

# The event bus (crosspad-platform-idf/EspEventBus.cpp) over a stand-in for
# esp_event: what a full queue costs its caller is counted.
add_executable(event_bus_tests
    test_event_bus_full.cpp
    ${PLATFORM_DIR}/EspEventBus.cpp
    ${CORE_DIR}/src/event/SubscriptionTable.cpp
    fakes/fake_idf.cpp
)
target_include_directories(event_bus_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
    ${PLATFORM_DIR}/include
    ${CORE_DIR}/include
)
target_link_libraries(event_bus_tests PRIVATE Catch2::Catch2WithMain)

# The CDC line assembler (main/include/cdc_line.h), header-only.
add_executable(cdc_line_tests test_cdc_line.cpp)
target_include_directories(cdc_line_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(cdc_line_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(cdc_line_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(cdc_line_tests PRIVATE -fsanitize=address,undefined)
endif()

# The ranged-read length of ASSETS_DUMP (main/include/fx_range.h), header-only.
add_executable(fx_range_tests test_fx_range.cpp)
target_include_directories(fx_range_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(fx_range_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(fx_range_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fx_range_tests PRIVATE -fsanitize=address,undefined)
endif()

# What a host's Program Change + Bank Select names (main/include/kit_pc.h),
# header-only and free of ESP and LVGL includes for exactly this test.
add_executable(kit_pc_tests test_kit_pc.cpp)
target_include_directories(kit_pc_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(kit_pc_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(kit_pc_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(kit_pc_tests PRIVATE -fsanitize=address,undefined)
endif()

# Whose home screen cfg_display/home_view is across the kits on one board
# (main/include/kit_home.h), header-only for exactly this test.
add_executable(kit_home_tests test_kit_home.cpp)
target_include_directories(kit_home_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(kit_home_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(kit_home_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(kit_home_tests PRIVATE -fsanitize=address,undefined)
endif()

# What a host's Control Change is worth and what one frame of pad colours is
# (main/include/host_midi_map.h), header-only for exactly this test.
add_executable(host_midi_tests test_host_midi.cpp)
target_include_directories(host_midi_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(host_midi_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(host_midi_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(host_midi_tests PRIVATE -fsanitize=address,undefined)
endif()

# The SysEx control surface's address space, frame grammar and give-back rule
# (main/include/surface_map.h), header-only for exactly this test.
add_executable(surface_map_tests test_surface_map.cpp)
target_include_directories(surface_map_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(surface_map_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(surface_map_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(surface_map_tests PRIVATE -fsanitize=address,undefined)
endif()

# Which bus a card is tried on, and what a failed mount says about the slot
# (components/bsp/crosspad/bsp_sdmmc.c). Built from a copy: beside the original
# its header would find the whole BSP. fakes_sd/sd_fake.h stands in for ESP-IDF,
# so the headers the two include are empty here.
set(SD_DIR ${CMAKE_CURRENT_BINARY_DIR}/bsp_sd)
configure_file(${MAIN_DIR}/../components/bsp/crosspad/bsp_sdmmc.c ${SD_DIR}/bsp_sdmmc.c COPYONLY)
configure_file(${MAIN_DIR}/../components/bsp/crosspad/include/bsp_sdmmc.h ${SD_DIR}/bsp_sdmmc.h COPYONLY)
foreach(h esp_log esp_err esp_vfs_fat sdmmc_cmd freertos/FreeRTOS freertos/task sdkconfig config
        crosspad_s3 driver/gpio driver/sdmmc_host lvgl esp_lvgl_port)
    file(WRITE ${SD_DIR}/${h}.h "")
endforeach()
if(NOT MSVC)
    add_executable(sd_mount_tests test_sd_mount.cpp ${SD_DIR}/bsp_sdmmc.c)
    target_include_directories(sd_mount_tests PRIVATE ${SD_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/fakes_sd)
    set_source_files_properties(${SD_DIR}/bsp_sdmmc.c PROPERTIES COMPILE_OPTIONS "-include;sd_fake.h")
    target_link_libraries(sd_mount_tests PRIVATE Catch2::Catch2WithMain)
endif()

# The settings write queue (crosspad-platform-base/NvsWriteQueue.cpp): the part
# of the store's deferral that is pure policy, so the cooldown, the read-back,
# the erase and the retry rules are pinned without a board and without NVS.
add_executable(nvs_write_queue_tests
    test_nvs_write_queue.cpp
    ${PLATFORM_DIR}/NvsWriteQueue.cpp
)
target_include_directories(nvs_write_queue_tests PRIVATE ${PLATFORM_DIR}/include)
target_link_libraries(nvs_write_queue_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(nvs_write_queue_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(nvs_write_queue_tests PRIVATE -fsanitize=address,undefined)
endif()

# What the pads and the speakers may take on battery
# (crosspad-platform-base/include/BatteryLimits.hpp), header-only.
add_executable(battery_limits_tests test_battery_limits.cpp)
target_include_directories(battery_limits_tests PRIVATE ${PLATFORM_DIR}/include)
target_link_libraries(battery_limits_tests PRIVATE Catch2::Catch2WithMain)

# When a boot's settings reach flash (components/crosspad-fw/include/switch_settings.h).
add_executable(switch_settings_tests
    test_switch_settings.cpp
    ${PLATFORM_DIR}/NvsWriteQueue.cpp
)
target_include_directories(switch_settings_tests PRIVATE ${PLATFORM_DIR}/include ${FW_DIR}/include)
target_link_libraries(switch_settings_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(switch_settings_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(switch_settings_tests PRIVATE -fsanitize=address,undefined)
endif()

# What a firmware download shows before its own first byte
# (components/crosspad-fw/include/fw_dl_progress.h), header-only for exactly this test.
add_executable(fw_dl_progress_tests test_fw_dl_progress.cpp)
target_include_directories(fw_dl_progress_tests PRIVATE ${MAIN_DIR}/../components/crosspad-fw/include)
target_link_libraries(fw_dl_progress_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(fw_dl_progress_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fw_dl_progress_tests PRIVATE -fsanitize=address,undefined)
endif()

# The FFT's bit reversal lists (components/crosspad-platform-idf/BitRevSwaps.hpp),
# header-only for exactly this test.
add_executable(bit_rev_swaps_tests test_bit_rev_swaps.cpp)
target_include_directories(bit_rev_swaps_tests PRIVATE ${MAIN_DIR}/../components/crosspad-platform-idf)
target_link_libraries(bit_rev_swaps_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(bit_rev_swaps_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(bit_rev_swaps_tests PRIVATE -fsanitize=address,undefined)
endif()

# An app's own sound added to every bus (AppSoundBus.hpp).
add_executable(app_sound_bus_tests test_app_sound_bus.cpp
    ${MAIN_DIR}/../components/crosspad-core/src/dsp/AudioKernels.cpp)
target_include_directories(app_sound_bus_tests PRIVATE
    ${MAIN_DIR}/../components/crosspad-platform-idf/include
    ${MAIN_DIR}/../components/crosspad-core/include)
target_link_libraries(app_sound_bus_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(app_sound_bus_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(app_sound_bus_tests PRIVATE -fsanitize=address,undefined)
endif()

# Who runs after a reset, the launcher or a slot (components/boot_handover):
# its decisions and the order of its writes, against a model of the stock
# bootloader and with the power cut after every write.
set(HANDOVER_DIR ${MAIN_DIR}/../components/boot_handover)
add_executable(boot_handover_tests
    test_boot_handover.cpp
    ${HANDOVER_DIR}/src/logic.cpp
    ${HANDOVER_DIR}/src/flow.cpp
)
target_include_directories(boot_handover_tests PRIVATE ${HANDOVER_DIR}/include)
target_link_libraries(boot_handover_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(boot_handover_tests PRIVATE -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(boot_handover_tests PRIVATE -fsanitize=address,undefined)
endif()

# The user's "Cancel" of a firmware download (components/crosspad-fw/include/fw_dl_cancel.h),
# with crosspad-core's own downloader behind it.
add_executable(fw_dl_cancel_tests
    test_fw_dl_cancel.cpp
    ${CORE_DIR}/src/fw/FwCatalog.cpp
    ${CORE_DIR}/src/fw/FwDownloader.cpp
    ${CORE_DIR}/src/fw/FwKit.cpp
    ${CORE_DIR}/src/fw/FwManifest.cpp
    ${CORE_DIR}/src/fw/FwPackage.cpp
    ${CORE_DIR}/src/fw/Semver.cpp
)
target_include_directories(fw_dl_cancel_tests PRIVATE ${FW_DIR}/include ${CORE_DIR}/include)
target_link_libraries(fw_dl_cancel_tests PRIVATE Catch2::Catch2WithMain ArduinoJson)
if(NOT MSVC)
    target_compile_options(fw_dl_cancel_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fw_dl_cancel_tests PRIVATE -fsanitize=address,undefined)
endif()

# Which settings a slot start saves and takes (components/crosspad-fw/include/fw_switch_plan.h),
# header-only for exactly this test.
add_executable(fw_switch_plan_tests test_fw_switch_plan.cpp)
target_include_directories(fw_switch_plan_tests PRIVATE ${FW_DIR}/include ${CORE_DIR}/include)
target_link_libraries(fw_switch_plan_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(fw_switch_plan_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fw_switch_plan_tests PRIVATE -fsanitize=address,undefined)
endif()

# The WiFi link's control task (components/crosspad-net/wifi_link.cpp) over a fake
# driver, timers and queue (fakes_net/).
add_executable(wifi_link_tests
    test_wifi_link.cpp
    fakes_net/fake_net.cpp
    ${NET_DIR}/wifi_link.cpp
    ${CORE_DIR}/src/net/WifiNetworkList.cpp
)
target_include_directories(wifi_link_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes_net
    ${NET_DIR}/include
    ${CORE_DIR}/include
)
target_link_libraries(wifi_link_tests PRIVATE Catch2::Catch2WithMain ArduinoJson)
if(NOT MSVC)
    target_compile_options(wifi_link_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(wifi_link_tests PRIVATE -fsanitize=address,undefined)
endif()

# The update checks and downloads (components/crosspad-fw/fw_updater.cpp) over fakes
# at its seams (fakes_fwu/ and the test itself).
add_executable(fw_updater_tests
    test_fw_updater.cpp
    ${FW_DIR}/fw_updater.cpp
    ${CORE_DIR}/src/event/SubscriptionTable.cpp
    ${CORE_DIR}/src/event/SyncEventBus.cpp
    ${CORE_DIR}/src/fw/FwCatalog.cpp
    ${CORE_DIR}/src/fw/FwDownloader.cpp
    ${CORE_DIR}/src/fw/FwKit.cpp
    ${CORE_DIR}/src/fw/FwManifest.cpp
    ${CORE_DIR}/src/fw/FwPackage.cpp
    ${CORE_DIR}/src/fw/FwSchedule.cpp
    ${CORE_DIR}/src/fw/Semver.cpp
    ${CORE_DIR}/src/pad/PadAnimator.cpp
    ${CORE_DIR}/src/pad/PadLedController.cpp
    ${CORE_DIR}/src/pad/PadManager.cpp
)
target_include_directories(fw_updater_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes_fwu
    ${FW_DIR}/include
    ${NET_DIR}/include
    ${MAIN_DIR}/../components/bsp/crosspad/include
    ${CORE_DIR}/include
)
target_link_libraries(fw_updater_tests PRIVATE Catch2::Catch2WithMain ArduinoJson)
if(NOT MSVC)
    target_compile_options(fw_updater_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fw_updater_tests PRIVATE -fsanitize=address,undefined)
endif()

# The updater's requests (components/crosspad-fw/fw_http.cpp) over a client that
# plays the server (fakes_http/ before fakes_fwu/).
add_executable(fw_http_tests test_fw_http.cpp ${FW_DIR}/fw_http.cpp)
target_include_directories(fw_http_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes_http
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes_fwu
    ${FW_DIR}/include
    ${CORE_DIR}/include
)
target_link_libraries(fw_http_tests PRIVATE Catch2::Catch2WithMain)

add_executable(fw_image_mark_tests test_fw_image_mark.cpp ${FW_DIR}/fw_image_mark.cpp)
target_include_directories(fw_image_mark_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/fakes_fwu ${FW_DIR}/include)
target_link_libraries(fw_image_mark_tests PRIVATE Catch2::Catch2WithMain)

# The launcher's home and its Wi-Fi page without a screen (../../launcher/main), with
# crosspad-gui's own model; the one LVGL type its headers name is in fakes_launcher/.
set(LAUNCHER_DIR ${MAIN_DIR}/../launcher/main)
set(GUI_DIR ${MAIN_DIR}/../components/crosspad-gui)
add_executable(launcher_model_tests
    test_launcher_home.cpp
    test_launcher_nets.cpp
    test_launcher_encoder.cpp
    ${LAUNCHER_DIR}/home_model.cpp
    ${LAUNCHER_DIR}/nets.cpp
    ${GUI_DIR}/src/launcher/LauncherHome.cpp
    ${CORE_DIR}/src/fw/FwCatalog.cpp
    ${CORE_DIR}/src/fw/FwKit.cpp
    ${CORE_DIR}/src/fw/FwManifest.cpp
    ${CORE_DIR}/src/fw/FwPackage.cpp
    ${CORE_DIR}/src/fw/FwStore.cpp
    ${CORE_DIR}/src/fw/Semver.cpp
    ${CORE_DIR}/src/net/WifiNetworkList.cpp
)
target_include_directories(launcher_model_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes_launcher
    ${LAUNCHER_DIR}
    ${GUI_DIR}/include
    ${GUI_DIR}/src
    ${FW_DIR}/include
    ${NET_DIR}/include
    ${CORE_DIR}/include
)
target_compile_definitions(launcher_model_tests PRIVATE USE_LVGL=1)
target_link_libraries(launcher_model_tests PRIVATE Catch2::Catch2WithMain ArduinoJson)
if(NOT MSVC)
    target_compile_options(launcher_model_tests PRIVATE -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(launcher_model_tests PRIVATE -fsanitize=address,undefined)
endif()

# FS_PUT against a card that refuses a write (main/file_transfer.cpp, whole,
# over fakes_fx/): the card is a temporary folder and RLIMIT_FSIZE fills
# it, so this one is for Linux and macOS.
if(UNIX)
    add_executable(file_transfer_tests
        test_file_transfer.cpp
        ${MAIN_DIR}/file_transfer.cpp
        fakes_fx/fake_fx.cpp
        fakes/fake_idf.cpp
    )
    target_include_directories(file_transfer_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/fakes_fx
        ${CMAKE_CURRENT_SOURCE_DIR}/fakes
        ${MAIN_DIR}/include
    )
    target_compile_definitions(file_transfer_tests PRIVATE
        FX_ROOT_SDCARD="card")
    target_link_libraries(file_transfer_tests PRIVATE Catch2::Catch2WithMain)
    target_compile_options(file_transfer_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(file_transfer_tests PRIVATE -fsanitize=address,undefined)
endif()

# What a slot with no record in the registry holds, after a Factory Reset or
# a flash over a blank NVS (components/crosspad-fw/include/fw_slot_adopt.h), header-only.
add_executable(fw_slot_adopt_tests test_fw_slot_adopt.cpp)
target_include_directories(fw_slot_adopt_tests PRIVATE ${FW_DIR}/include ${CORE_DIR}/include)
target_link_libraries(fw_slot_adopt_tests PRIVATE Catch2::Catch2WithMain)

# The card behind the USB drive (main/msc_card_io.cpp) over a card in memory:
# what reaches the card, in what lengths, and what the host is told. Once with
# the ESP32-S3's runs and once with the ESP32-P4's.
foreach(chip s3 p4)
    set(t msc_card_io_${chip}_tests)
    add_executable(${t}
        test_msc_card_io.cpp
        ${MAIN_DIR}/msc_card_io.cpp
        fakes/fake_idf.cpp
    )
    target_include_directories(${t} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/fakes
        ${MAIN_DIR}/include
    )
    target_compile_definitions(${t} PRIVATE MSC_CARD_WAIT_MS=1000)
    target_link_libraries(${t} PRIVATE Catch2::Catch2WithMain)
    if(NOT MSVC)
        target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${t} PRIVATE -fsanitize=address,undefined)
    endif()
endforeach()
target_compile_definitions(msc_card_io_p4_tests PRIVATE SOC_SDMMC_PSRAM_DMA_CAPABLE=1)

# The state line of the USB drive screen (main/include/usb_transfer_state.h),
# header-only for exactly this test: what ends an eject and what does not.
add_executable(usb_transfer_state_tests test_usb_transfer_state.cpp)
target_include_directories(usb_transfer_state_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
    ${MAIN_DIR}/include
)
target_link_libraries(usb_transfer_state_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(usb_transfer_state_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(usb_transfer_state_tests PRIVATE -fsanitize=address,undefined)
endif()

# The firmware's full-screen windows (main/gui) over a headless LVGL and all of
# crosspad-gui, on the fixture of crosspad-gui's own tests: who has the encoder
# while they open and close over each other. The rest of the firmware is faked
# in the test.
FetchContent_Declare(ArduinoJson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.3.0)
# The managed component lvgl/lvgl 9.3.0, configured by crosspad-gui's
# tests/lv_conf.h: SOURCE_SUBDIR points nowhere so LVGL's own CMake is not used.
FetchContent_Declare(lvgl GIT_REPOSITORY https://github.com/lvgl/lvgl.git GIT_TAG v9.3.0 SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(ArduinoJson lvgl)
set(GUI_DIR ${MAIN_DIR}/../components/crosspad-gui)
file(GLOB_RECURSE LVGL_SOURCES ${lvgl_SOURCE_DIR}/src/*.c)
add_library(lvgl_host STATIC ${LVGL_SOURCES})
target_include_directories(lvgl_host PUBLIC ${lvgl_SOURCE_DIR} ${lvgl_SOURCE_DIR}/src ${GUI_DIR}/tests)
target_compile_definitions(lvgl_host PUBLIC LV_CONF_INCLUDE_SIMPLE)
include(${GUI_DIR}/cmake/crosspad_gui_fonts.cmake)
crosspad_gui_replace_lvgl_fonts(lvgl_host)

file(GLOB_RECURSE CORE_SOURCES ${CORE_DIR}/src/*.cpp)
list(FILTER CORE_SOURCES EXCLUDE REGEX "/Stm32Manager\\.cpp$")
file(GLOB_RECURSE GUI_SOURCES ${GUI_DIR}/src/*.cpp ${GUI_DIR}/src/*.c)
add_library(crosspad_gui_host STATIC ${CORE_SOURCES} ${GUI_SOURCES}
    ${GUI_DIR}/tests/lvgl_headless.cpp
    ${GUI_DIR}/tests/gui_test_platform.cpp
    ${GUI_DIR}/tests/fw_fake_service.cpp
    ${GUI_DIR}/tests/png_write.cpp
)
target_include_directories(crosspad_gui_host PUBLIC ${GUI_DIR}/include ${GUI_DIR}/tests ${CORE_DIR}/include)
target_compile_definitions(crosspad_gui_host PUBLIC USE_LVGL=1)
target_link_libraries(crosspad_gui_host PUBLIC lvgl_host ArduinoJson)

add_executable(overlay_encoder_tests
    test_overlay_encoder.cpp
    ${MAIN_DIR}/gui/acct_pair_overlay.cpp
    ${MAIN_DIR}/gui/fw_flow_overlay.cpp
    ${MAIN_DIR}/gui/wifi_page_opts.cpp
    ${NET_DIR}/wifi_page.cpp
)
target_include_directories(overlay_encoder_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/overlays
    ${MAIN_DIR}/include
    ${FW_DIR}/include
    ${NET_DIR}/include
)
target_compile_definitions(overlay_encoder_tests PRIVATE CROSSPAD_LINK_PAGE="crosspad.app/link")
target_link_libraries(overlay_encoder_tests PRIVATE crosspad_gui_host Catch2::Catch2WithMain)

# What a saved instrument keeps of its zones' samples
# (main/include/instrument_files.hpp) over files of the host.
FetchContent_Declare(
    ArduinoJson
    GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
    GIT_TAG        v7.3.0
)
FetchContent_MakeAvailable(ArduinoJson)
add_subdirectory(${CORE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/crosspad-core EXCLUDE_FROM_ALL)
add_executable(instrument_files_tests test_instrument_files.cpp)
target_include_directories(instrument_files_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(instrument_files_tests PRIVATE crosspad-core Catch2::Catch2WithMain)

# MSVC has no __attribute__; these two build sources that carry one.
if(MSVC)
    foreach(t hil_text_tests midi_parser_tests)
        target_compile_options(${t} PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/msvc_gnu_attributes.h")
    endforeach()
endif()

include(CTest)
include(Catch)
catch_discover_tests(hil_text_tests)
catch_discover_tests(lv_async_safe_tests)
catch_discover_tests(midi_parser_tests)
catch_discover_tests(event_bus_tests)
if(NOT MSVC)
    catch_discover_tests(usb_midi_wedge_tests)
endif()

catch_discover_tests(imu_midi_tilt_tests)
catch_discover_tests(cdc_line_tests)
catch_discover_tests(kit_pc_tests)
catch_discover_tests(fx_range_tests)
catch_discover_tests(host_midi_tests)
catch_discover_tests(kit_home_tests)
catch_discover_tests(surface_map_tests)
if(NOT MSVC)
    catch_discover_tests(sd_mount_tests)
endif()
catch_discover_tests(nvs_write_queue_tests)
if(UNIX)
    catch_discover_tests(file_transfer_tests)
endif()

catch_discover_tests(battery_limits_tests)

catch_discover_tests(switch_settings_tests)
catch_discover_tests(fw_dl_progress_tests)
catch_discover_tests(bit_rev_swaps_tests)
catch_discover_tests(app_sound_bus_tests)
catch_discover_tests(boot_handover_tests)
catch_discover_tests(fw_dl_cancel_tests)
catch_discover_tests(fw_switch_plan_tests)
catch_discover_tests(wifi_link_tests)
catch_discover_tests(fw_updater_tests)
catch_discover_tests(fw_http_tests)
catch_discover_tests(fw_image_mark_tests)
catch_discover_tests(launcher_model_tests)
catch_discover_tests(fw_slot_adopt_tests)

catch_discover_tests(overlay_encoder_tests)

catch_discover_tests(instrument_files_tests)
catch_discover_tests(msc_card_io_s3_tests TEST_PREFIX "S3: ")
catch_discover_tests(msc_card_io_p4_tests TEST_PREFIX "P4: ")
catch_discover_tests(usb_transfer_state_tests)
