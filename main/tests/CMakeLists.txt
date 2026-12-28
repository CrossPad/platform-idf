# ── Host tests for the board's CDC text (main/hil_text.cpp) ──
# The exact lines crosspad-hil parses, pinned without a board:
#   cmake -S main/tests -B main/tests/build && cmake --build main/tests/build
#   ctest --test-dir main/tests/build --output-on-failure

cmake_minimum_required(VERSION 3.14)
project(crosspad-hil-text-tests CXX)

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

# The MIDI library's parser as the board has it, header-only.
add_executable(midi_parser_tests test_midi_parser.cpp)
target_include_directories(midi_parser_tests SYSTEM PRIVATE ${MAIN_DIR}/../components/arduino_midi_library/src)
target_link_libraries(midi_parser_tests PRIVATE Catch2::Catch2WithMain)

# The CDC line assembler (main/include/cdc_line.h), header-only.
add_executable(cdc_line_tests test_cdc_line.cpp)
target_include_directories(cdc_line_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(cdc_line_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(cdc_line_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(cdc_line_tests PRIVATE -fsanitize=address,undefined)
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

include(CTest)
include(Catch)
catch_discover_tests(hil_text_tests)
catch_discover_tests(lv_async_safe_tests)
catch_discover_tests(midi_parser_tests)
catch_discover_tests(cdc_line_tests)
catch_discover_tests(kit_pc_tests)
catch_discover_tests(host_midi_tests)
catch_discover_tests(surface_map_tests)
catch_discover_tests(nvs_write_queue_tests)
catch_discover_tests(fw_dl_progress_tests)
catch_discover_tests(bit_rev_swaps_tests)
catch_discover_tests(boot_handover_tests)
catch_discover_tests(fw_dl_cancel_tests)
catch_discover_tests(fw_switch_plan_tests)
catch_discover_tests(wifi_link_tests)
catch_discover_tests(fw_updater_tests)
catch_discover_tests(fw_http_tests)
catch_discover_tests(fw_image_mark_tests)
catch_discover_tests(launcher_model_tests)
catch_discover_tests(msc_card_io_s3_tests TEST_PREFIX "S3: ")
catch_discover_tests(msc_card_io_p4_tests TEST_PREFIX "P4: ")
