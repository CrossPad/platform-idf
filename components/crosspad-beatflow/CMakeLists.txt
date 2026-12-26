# Beat Flow -- ESP-IDF component.
#
# The one app of the beatflow firmware kit (crosspad-app.json "kits"): built into
# that image only. In any other kit it is a component with no sources, so the
# full firmware carries no Beat Flow code -- every kB of an image is a kB of PSRAM
# (it is copied there at boot). The requirements stay the same either way:
# ESP-IDF reads them in an early pass that does not know the kit.
#
# The engine (sequencer, sampler, chop, file, export) is portable and has
# host tests: cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build

set(_bf_srcs "")
set(_bf_kit "full")
if(DEFINED CROSSPAD_FW_KIT)
    set(_bf_kit "${CROSSPAD_FW_KIT}")
endif()
file(READ "${CMAKE_CURRENT_LIST_DIR}/crosspad-app.json" _bf_app_json)
string(JSON _bf_kit_count LENGTH "${_bf_app_json}" kits)
math(EXPR _bf_last "${_bf_kit_count} - 1")
foreach(_i RANGE ${_bf_last})
    string(JSON _k GET "${_bf_app_json}" kits ${_i})
    if(_k STREQUAL _bf_kit)
        file(GLOB _bf_srcs "${CMAKE_CURRENT_LIST_DIR}/src/*.cpp")
    endif()
endforeach()

idf_component_register(
    SRCS ${_bf_srcs}
    INCLUDE_DIRS include
    REQUIRES
        crosspad-core
        crosspad-gui
        lvgl
        bblanchon__ArduinoJson
)

if(_bf_srcs)
    # A task's stack here is 5 to 16 kB and the host's is 8 MB: a function that puts a
    # beat on it passes every host test and takes the board down.
    target_compile_options(${COMPONENT_LIB} PRIVATE -Werror=frame-larger-than=6400)
    # WHOLE_ARCHIVE keeps the REGISTER_APP-generated _register_BeatFlow_app()
    # alive through linking -- main calls it via AppRegistry_InitAll().
    set_property(TARGET ${COMPONENT_LIB} PROPERTY WHOLE_ARCHIVE ON)
    # The render path runs every audio block, and somebody waits for SLICER's FX: -O2 as the other audio code (CLAUDE.md, Build Gotchas).
    set_source_files_properties(
        ${CMAKE_CURRENT_LIST_DIR}/src/BeatEngine.cpp
        ${CMAKE_CURRENT_LIST_DIR}/src/BeatPlayer.cpp
        ${CMAKE_CURRENT_LIST_DIR}/src/MasterBus.cpp
        ${CMAKE_CURRENT_LIST_DIR}/src/SampleTone.cpp
        ${CMAKE_CURRENT_LIST_DIR}/src/Space.cpp
        ${CMAKE_CURRENT_LIST_DIR}/src/StudioSampler.cpp
        PROPERTIES COMPILE_OPTIONS "-O2")
endif()
