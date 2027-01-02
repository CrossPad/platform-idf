set(_studio "${CMAKE_CURRENT_LIST_DIR}/../../main")

# The kits' large icons: a package from the store carries the small one only.
set(_icons "${CMAKE_CURRENT_BINARY_DIR}/large_icons.bin")
set(_profiles "${CMAKE_CURRENT_LIST_DIR}/../../config/profiles")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    file(GLOB _pngs CONFIGURE_DEPENDS "${_profiles}/icons/96/*.png")
    set(_icon_tool "${CMAKE_CURRENT_LIST_DIR}/../../tools/fw_icon.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_pngs} "${_icon_tool}")
    idf_build_get_property(_python PYTHON)
    execute_process(COMMAND "${_python}" "${_icon_tool}" bundle ${_pngs} -o "${_icons}" COMMAND_ERROR_IS_FATAL ANY)
endif()

idf_component_register(
    SRCS "launcher_main.cpp" "board.cpp" "services.cpp" "hosts.cpp" "image_desc.c"
         "screen.cpp" "home.cpp" "home_model.cpp" "nets.cpp" "prefs.cpp" "wifi_ui.cpp" "icons.cpp"
         "${_studio}/lvgl_mem_psram.c" "${_studio}/wrap_stats.c" "${_studio}/lv_async_safe.cpp"
    INCLUDE_DIRS "."
    EMBED_FILES "${_icons}"
    PRIV_REQUIRES boot_handover power_gate crosspad-core crosspad-fw crosspad-gui crosspad-net crosspad-platform-base crosspad-seal
                  crosspad stm32_hal app_update driver esp_app_format esp_event esp_partition esp_timer
                  espressif__esp_lvgl_port lvgl__lvgl nvs_flash)
# The call counters of the wraps and lv_async_safe.h, and no other header of Studio's.
set_source_files_properties("${_studio}/lvgl_mem_psram.c" "${_studio}/wrap_stats.c"
    "${_studio}/lv_async_safe.cpp" "screen.cpp" "home.cpp"
    PROPERTIES INCLUDE_DIRECTORIES "${_studio}/include")

# The descriptor is a variable nobody calls into, and LVGL's allocator goes to
# PSRAM: both as in ../../main/CMakeLists.txt, where the why is.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,-u,s_fw_image_desc"
    "-Wl,--wrap=lv_malloc_core" "-Wl,--wrap=lv_realloc_core" "-Wl,--wrap=lv_free_core"
    "-Wl,-u,__wrap_lv_malloc_core" "-Wl,-u,__wrap_lv_realloc_core" "-Wl,-u,__wrap_lv_free_core"
    "-u lv_mem_init" "-u lv_mem_deinit" "-u lv_mem_add_pool" "-u lv_mem_remove_pool"
    "-u lv_malloc_core" "-u lv_realloc_core" "-u lv_free_core" "-u lv_mem_monitor_core" "-u lv_mem_test_core")
idf_component_get_property(_lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_include_directories(${_lvgl_lib} PUBLIC "${_studio}/lvgl_assert")
