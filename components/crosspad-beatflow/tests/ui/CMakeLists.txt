# The whole app on a host: its real screen (LVGL headless, crosspad-gui's test
# harness), its worker over a folder that stands in for the card, the audio
# node rendered by the test. Build and run:
#   cmake -S tests/ui -B tests/ui/build && cmake --build tests/ui/build && tests/ui/build/beatflow_ui [folder for PNGs]
cmake_minimum_required(VERSION 3.16)
project(crosspad-beatflow-ui C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(BF_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(GUI_DIR ${BF_DIR}/../crosspad-gui)
set(CORE_DIR ${BF_DIR}/../crosspad-core)
include(FetchContent)
FetchContent_Declare(ArduinoJson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2)
FetchContent_Declare(lvgl GIT_REPOSITORY https://github.com/lvgl/lvgl.git GIT_TAG v9.3.0 SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(ArduinoJson lvgl)
find_package(Threads REQUIRED)
file(GLOB_RECURSE LVGL_SOURCES ${lvgl_SOURCE_DIR}/src/*.c)
add_library(lvgl_host STATIC ${LVGL_SOURCES})
target_include_directories(lvgl_host PUBLIC ${lvgl_SOURCE_DIR} ${lvgl_SOURCE_DIR}/src ${GUI_DIR}/tests)
target_compile_definitions(lvgl_host PUBLIC LV_CONF_INCLUDE_SIMPLE)
include(${GUI_DIR}/cmake/crosspad_gui_fonts.cmake)
crosspad_gui_replace_lvgl_fonts(lvgl_host)
file(GLOB_RECURSE CORE_SOURCES ${CORE_DIR}/src/*.cpp)
list(FILTER CORE_SOURCES EXCLUDE REGEX "/Stm32Manager\\.cpp$")
file(GLOB_RECURSE GUI_SOURCES ${GUI_DIR}/src/*.cpp ${GUI_DIR}/src/*.c)
file(GLOB BF_SOURCES ${BF_DIR}/src/*.cpp)
list(FILTER BF_SOURCES EXCLUDE REGEX "/BeatFlowApp\\.cpp$")   # included by ui_main.cpp
# The host's stack is 8 MB, a task's here 5 to 16 kB: a big frame is an error, as on the board.
set_source_files_properties(${BF_SOURCES} PROPERTIES COMPILE_OPTIONS "-Werror=frame-larger-than=8192")
add_executable(beatflow_ui ui_main.cpp ${BF_SOURCES} ${CORE_SOURCES} ${GUI_SOURCES}
    ${GUI_DIR}/tests/lvgl_headless.cpp ${GUI_DIR}/tests/gui_test_platform.cpp ${GUI_DIR}/tests/png_write.cpp
    ${GUI_DIR}/tests/fw_fake_service.cpp)
target_include_directories(beatflow_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/rtos ${BF_DIR}/include ${BF_DIR}/src
    ${GUI_DIR}/include ${GUI_DIR}/tests ${CORE_DIR}/include)
target_compile_definitions(beatflow_ui PRIVATE USE_LVGL=1)
target_link_libraries(beatflow_ui PRIVATE lvgl_host ArduinoJson Threads::Threads)
