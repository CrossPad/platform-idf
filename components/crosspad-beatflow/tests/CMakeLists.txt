# Host tests for Beat Flow's engine: the sequencer and the RAM sampler, no
# LVGL, no board. Build and run:
#   cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build
# Offline: -DFETCHCONTENT_SOURCE_DIR_CATCH2=<a Catch2 v3 checkout>.
cmake_minimum_required(VERSION 3.14)
project(crosspad-beatflow-tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-core"
    CACHE PATH "crosspad-core checkout (headers only)")

include(FetchContent)
FetchContent_Declare(Catch2 GIT_REPOSITORY https://github.com/catchorg/Catch2.git GIT_TAG v3.5.0)
FetchContent_MakeAvailable(Catch2)

set(BF_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
file(GLOB TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp")
set(ARDUINOJSON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../managed_components/bblanchon__ArduinoJson/src"
    CACHE PATH "ArduinoJson's src/ (header only)")
# The portable engine: everything but the app (BeatFlowApp*.cpp needs LVGL).
add_executable(beatflow_tests ${TEST_SOURCES}
    ${BF_DIR}/src/BeatEngine.cpp
    ${BF_DIR}/src/BeatFile.cpp
    ${BF_DIR}/src/BeatPlayer.cpp
    ${BF_DIR}/src/Chop.cpp
    ${BF_DIR}/src/Export.cpp
    ${BF_DIR}/src/MasterBus.cpp
    ${BF_DIR}/src/RamSampler.cpp
    ${BF_DIR}/src/CardSound.cpp
    ${CROSSPAD_CORE_DIR}/src/platform/FileSystem.cpp
    ${CROSSPAD_CORE_DIR}/src/platform/PosixFileSystem.cpp
    ${CROSSPAD_CORE_DIR}/src/sampler/BlockPool.cpp
    ${CROSSPAD_CORE_DIR}/src/sampler/StreamWindow.cpp)
target_include_directories(beatflow_tests PRIVATE ${BF_DIR}/include ${CROSSPAD_CORE_DIR}/include ${ARDUINOJSON_DIR})
target_link_libraries(beatflow_tests PRIVATE Catch2::Catch2WithMain)
target_compile_options(beatflow_tests PRIVATE -Wall -Wextra)
include(CTest)
include(Catch)
catch_discover_tests(beatflow_tests)
