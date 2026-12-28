# The part of the platform every CrossPad firmware needs, the launcher too: the
# STM link's MIDI transport, the pads' LEDs, the event bus and the settings
# store. No Bluetooth, no audio, no sampler: those are in crosspad-platform-idf,
# which builds on this.

if(IDF_TARGET STREQUAL "esp32s3")
    set(_s3_srcs "EspStm32MidiTransport.cpp")
    set(_s3_requires stm32_hal crosspad)
else()
    set(_s3_srcs "")
    set(_s3_requires "")
endif()

idf_component_register(
    SRCS
        "EspEventBus.cpp"
        "EspLedStrip.cpp"
        "NvsSettingsStore.cpp"
        "nothrow_new.cpp"      # new (std::nothrow) without C++ exceptions
        "NvsWriteQueue.cpp"    # the settings write queue: policy only, no ESP, host-tested
        ${_s3_srcs}
    INCLUDE_DIRS
        "include"
    REQUIRES
        crosspad-core
        arduino_midi_library
        esp_event
        nvs_flash
        espressif__led_strip
        ${_s3_requires}
    PRIV_REQUIRES
        driver
        esp_timer
)

if(NOT CONFIG_COMPILER_CXX_EXCEPTIONS)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u _ZnwjRKSt9nothrow_t")
endif()

# Built like the rest of the platform (main/CMakeLists.txt, _hot_flags): the
# MIDI byte path -O2, what runs per press or per second -Os.
target_compile_options(${COMPONENT_LIB} PRIVATE -fipa-sra)
if(IDF_TARGET STREQUAL "esp32s3")
    set_source_files_properties(EspStm32MidiTransport.cpp PROPERTIES COMPILE_OPTIONS -O2)
endif()
set_source_files_properties(NvsWriteQueue.cpp PROPERTIES COMPILE_OPTIONS -O2)
