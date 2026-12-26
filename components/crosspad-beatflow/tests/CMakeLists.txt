# Host tests for Beat Flow's engine: the sequencer and Studio's sampler, no
# LVGL, no board. Build and run:
#   cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build
# Offline: -DFETCHCONTENT_SOURCE_DIR_CATCH2=<a Catch2 v3 checkout>.
cmake_minimum_required(VERSION 3.14)
project(crosspad-beatflow-tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-core"
    CACHE PATH "crosspad-core checkout")

include(FetchContent)
FetchContent_Declare(Catch2 GIT_REPOSITORY https://github.com/catchorg/Catch2.git GIT_TAG v3.5.0)
FetchContent_MakeAvailable(Catch2)

set(BF_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
file(GLOB TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp")
set(ARDUINOJSON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../managed_components/bblanchon__ArduinoJson/src"
    CACHE PATH "ArduinoJson's src/ (header only)")
# The portable engine: everything but the app and its worker (LVGL, a task), on
# crosspad-core's engines.
file(GLOB_RECURSE CORE_SOURCES "${CROSSPAD_CORE_DIR}/src/*.cpp")
list(FILTER CORE_SOURCES EXCLUDE REGEX "/Stm32Manager\\.cpp$")
add_library(core_host STATIC ${CORE_SOURCES})
target_include_directories(core_host PUBLIC ${CROSSPAD_CORE_DIR}/include ${ARDUINOJSON_DIR})
add_executable(beatflow_tests ${TEST_SOURCES}
    ${BF_DIR}/src/BeatEngine.cpp
    ${BF_DIR}/src/BeatFile.cpp
    ${BF_DIR}/src/BeatPlayer.cpp
    ${BF_DIR}/src/Chop.cpp
    ${BF_DIR}/src/Export.cpp
    ${BF_DIR}/src/MasterBus.cpp
    ${BF_DIR}/src/StudioKit.cpp
    ${BF_DIR}/src/StudioSampler.cpp
    ${BF_DIR}/src/CardSound.cpp
    ${BF_DIR}/src/MicClean.cpp
    ${BF_DIR}/src/SampleTone.cpp
    ${BF_DIR}/src/Space.cpp)
target_include_directories(beatflow_tests PRIVATE ${BF_DIR}/include ${CROSSPAD_CORE_DIR}/include ${ARDUINOJSON_DIR})
target_link_libraries(beatflow_tests PRIVATE core_host Catch2::Catch2WithMain)
target_compile_options(beatflow_tests PRIVATE -Wall -Wextra)
include(CTest)
include(Catch)
catch_discover_tests(beatflow_tests)
