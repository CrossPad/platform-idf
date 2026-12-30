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

set(MAIN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(CORE_DIR ${MAIN_DIR}/../components/crosspad-core)
set(PLATFORM_DIR ${MAIN_DIR}/../components/crosspad-platform-idf)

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

# The settings write queue (crosspad-platform-idf/NvsWriteQueue.cpp): the part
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
# (main/include/fw_dl_progress.h), header-only for exactly this test.
add_executable(fw_dl_progress_tests test_fw_dl_progress.cpp)
target_include_directories(fw_dl_progress_tests PRIVATE ${MAIN_DIR}/include)
target_link_libraries(fw_dl_progress_tests PRIVATE Catch2::Catch2WithMain)
if(NOT MSVC)
    target_compile_options(fw_dl_progress_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fw_dl_progress_tests PRIVATE -fsanitize=address,undefined)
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
    ${MAIN_DIR}/gui/wifi_page.cpp
)
target_include_directories(overlay_encoder_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/overlays
    ${MAIN_DIR}/include
)
target_compile_definitions(overlay_encoder_tests PRIVATE CROSSPAD_LINK_PAGE="crosspad.app/link")
target_link_libraries(overlay_encoder_tests PRIVATE crosspad_gui_host Catch2::Catch2WithMain)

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
catch_discover_tests(overlay_encoder_tests)
catch_discover_tests(msc_card_io_s3_tests TEST_PREFIX "S3: ")
catch_discover_tests(msc_card_io_p4_tests TEST_PREFIX "P4: ")
