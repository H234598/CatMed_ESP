cmake_minimum_required(VERSION 3.16)
project(katmed_ui_host LANGUAGES C CXX)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../")
set(UI "${CMAKE_CURRENT_LIST_DIR}/..")
set(KATMED_HOST_CONFIG_DIR "${ROOT}/firmware/build-a61-c3/config" CACHE PATH "Generated C3 SDK config for host checks")
set(KATMED_UI_HOST_LVGL_SOURCE "${ROOT}/firmware/build-a61-c3/katmed-overrides/lvgl__lvgl"
    CACHE PATH "LVGL source for the existing host tests")
option(KATMED_UI_HOST_LVGL_ONLY "Build only the LVGL host library" OFF)
option(KATMED_UI_HOST_MEM34 "Exercise the firmware's 34 KiB LVGL pool" OFF)
if(KATMED_UI_HOST_MEM34)
    set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_LIST_DIR}/lv_conf_34k.h" CACHE PATH "" FORCE)
else()
    set(LV_BUILD_CONF_PATH "${ROOT}/firmware/components/katmed_images/host/lv_conf.h"
        CACHE PATH "" FORCE)
endif()
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
execute_process(COMMAND /usr/bin/python3 "${ROOT}/tools/prepare_iot_bridge_compat.py"
    --verify-host-lvgl "${KATMED_UI_HOST_LVGL_SOURCE}"
    RESULT_VARIABLE KATMED_HOST_LVGL_RESULT)
if(NOT KATMED_HOST_LVGL_RESULT EQUAL 0)
    message(FATAL_ERROR "Prepared host LVGL tree failed verification")
endif()
add_subdirectory("${KATMED_UI_HOST_LVGL_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl")
if(KATMED_UI_HOST_LVGL_ONLY)
    return()
endif()
set(KATMED_I18N_FONT_SOURCES
    "${UI}/katmed_font_i18n_12.c" "${UI}/katmed_font_i18n_14.c")

add_executable(check_ui_surface
    "${ROOT}/tests/check_ui_surface.c"
    "${UI}/navigation.c" "${UI}/clock_view.c" "${UI}/ui.c" "${UI}/morse.c" "${UI}/i18n_catalog.c" "${UI}/i18n_date.c"
    "${UI}/katmed_font_10.c" "${UI}/katmed_font_12.c"
    "${UI}/katmed_font_14.c" "${UI}/katmed_font_26.c"
    ${KATMED_I18N_FONT_SOURCES}
    "${ROOT}/firmware/components/katmed_reset/katmed_reset_journal.c"
    "${ROOT}/firmware/components/katmed_core/katmed_core.cpp")
target_include_directories(check_ui_surface PRIVATE
    "${ROOT}/firmware/boards"
    "${UI}/include"
    "${ROOT}/firmware/components/katmed_core/include"
    "${ROOT}/firmware/components/katmed_reset/include"
    "${ROOT}/firmware/components/katmed_images/include")
target_compile_definitions(check_ui_surface PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_ui_surface PRIVATE -Wall -Wextra -Werror)
target_compile_features(check_ui_surface PRIVATE cxx_std_17)
target_link_libraries(check_ui_surface PRIVATE lvgl m)
# Account actual requested bytes in this existing host test only, not TLSF slack.
target_compile_definitions(check_ui_surface PRIVATE KATMED_SURFACE_ALLOC_ACCOUNTING=1)
target_link_options(check_ui_surface PRIVATE
    "LINKER:--wrap=lv_malloc_core"
    "LINKER:--wrap=lv_realloc_core"
    "LINKER:--wrap=lv_free_core")

add_executable(check_ui_morse
    "${ROOT}/tests/check_ui_morse.c"
    "${UI}/navigation.c" "${UI}/clock_view.c" "${UI}/ui.c" "${UI}/morse.c" "${UI}/i18n_catalog.c" "${UI}/i18n_date.c"
    "${UI}/katmed_font_10.c" "${UI}/katmed_font_12.c"
    "${UI}/katmed_font_14.c" "${UI}/katmed_font_26.c"
    ${KATMED_I18N_FONT_SOURCES}
    "${ROOT}/firmware/components/katmed_reset/katmed_reset_journal.c"
    "${ROOT}/firmware/components/katmed_core/katmed_core.cpp")
target_include_directories(check_ui_morse PRIVATE
    "${ROOT}/firmware/boards"
    "${UI}/include"
    "${ROOT}/firmware/components/katmed_core/include"
    "${ROOT}/firmware/components/katmed_reset/include"
    "${ROOT}/firmware/components/katmed_images/include")
target_compile_definitions(check_ui_morse PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_ui_morse PRIVATE -Wall -Wextra -Werror)
target_compile_features(check_ui_morse PRIVATE cxx_std_17)
target_link_libraries(check_ui_morse PRIVATE lvgl m)

add_executable(check_morse_engine
    "${ROOT}/tests/check_morse_engine.c" "${UI}/morse.c")
target_include_directories(check_morse_engine PRIVATE "${UI}/include")
target_compile_options(check_morse_engine PRIVATE -Wall -Wextra -Werror)

add_executable(check_ui_navigation
    "${ROOT}/tests/check_ui_navigation.c" "${UI}/navigation.c")
target_include_directories(check_ui_navigation PRIVATE
    "${UI}/include" "${ROOT}/firmware/components/katmed_core/include")
target_compile_options(check_ui_navigation PRIVATE -Wall -Wextra -Werror)

add_executable(check_ui_interaction
    "${ROOT}/tests/check_ui_interaction.c"
    "${UI}/navigation.c" "${UI}/clock_view.c" "${UI}/ui.c" "${UI}/morse.c" "${UI}/i18n_catalog.c" "${UI}/i18n_date.c"
    "${UI}/katmed_font_10.c" "${UI}/katmed_font_12.c"
    "${UI}/katmed_font_14.c" "${UI}/katmed_font_26.c"
    ${KATMED_I18N_FONT_SOURCES}
    "${ROOT}/firmware/components/katmed_reset/katmed_reset_journal.c"
    "${ROOT}/firmware/components/katmed_core/katmed_core.cpp")
target_include_directories(check_ui_interaction PRIVATE "${UI}/include"
    "${ROOT}/firmware/boards"
    "${ROOT}/firmware/components/katmed_core/include"
    "${ROOT}/firmware/components/katmed_reset/include"
    "${ROOT}/firmware/components/katmed_images/include")
target_compile_definitions(check_ui_interaction PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_ui_interaction PRIVATE -Wall -Wextra -Werror)
target_link_libraries(check_ui_interaction PRIVATE lvgl m)
enable_testing()
add_executable(check_settings_values
    "${ROOT}/tests/host_store/check_settings_values.c"
    "${UI}/navigation.c" "${UI}/clock_view.c" "${UI}/ui.c" "${UI}/morse.c" "${UI}/i18n_catalog.c" "${UI}/i18n_date.c"
    "${UI}/katmed_font_10.c" "${UI}/katmed_font_12.c"
    "${UI}/katmed_font_14.c" "${UI}/katmed_font_26.c"
    ${KATMED_I18N_FONT_SOURCES}
    "${ROOT}/firmware/components/katmed_core/katmed_core.cpp"
    "${ROOT}/firmware/components/katmed_store/katmed_store.cpp"
    "${ROOT}/firmware/components/katmed_time/katmed_time.c")
target_include_directories(check_settings_values PRIVATE
    "${ROOT}/tests/host_store/stubs" "${ROOT}/tests/host_main/stubs"
    "${ROOT}/firmware/components/katmed_config_bridge/include"
    "${ROOT}/firmware/components/katmed_web/include"
    "${ROOT}/firmware/main" "${ROOT}/firmware/components/board/include"
    "${ROOT}/firmware/components/katmed_reset/include"
    "${ROOT}/firmware/components/katmed_acme/include"
    "${ROOT}/firmware/components/katmed_security/include"
    "${ROOT}/firmware/components/katmed_import/include"
    "${UI}/include" "${ROOT}/firmware/components/katmed_core/include"
    "${ROOT}/firmware/components/katmed_store/include"
    "${ROOT}/firmware/components/katmed_time/include"
    "${ROOT}/firmware/components/katmed_mesh/include"
    "${ROOT}/firmware/components/katmed_images/include")
target_compile_definitions(check_settings_values PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_settings_values PRIVATE -Wall -Wextra -Werror
    -Wno-unused-variable -ffunction-sections -fdata-sections)
target_compile_features(check_settings_values PRIVATE cxx_std_17)
target_link_options(check_settings_values PRIVATE -Wl,--gc-sections)
target_link_libraries(check_settings_values PRIVATE lvgl m z)
foreach(format IN ITEMS "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    add_test(NAME settings_values_${width}x${height}
        COMMAND check_settings_values ${width} ${height})
endforeach()
add_test(NAME ui_navigation COMMAND check_ui_navigation)
add_test(NAME local_morse COMMAND check_morse_engine)
add_test(NAME ui_seltsam COMMAND check_ui_morse)
foreach(format IN ITEMS "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    add_test(NAME interaction_${width}x${height} COMMAND check_ui_interaction ${width} ${height})
endforeach()

# Real UI/Main/Store and original image decoder regression; pinned SDK only.
include("${ROOT}/tools/host_sdk.cmake")
set(MBEDTLS_FRAMEWORK_DIR "${KATMED_MBEDTLS_SOURCE}/framework")
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
include_directories("${KATMED_MBEDTLS_SOURCE}/../port/include"
    "${KATMED_HOST_CONFIG_DIR}")
add_subdirectory("${KATMED_MBEDTLS_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/mbedtls" EXCLUDE_FROM_ALL)
target_include_directories(tfpsacrypto PUBLIC "${KATMED_MBEDTLS_SOURCE}/../port/include")
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/refinement_catalog.c"
    COMMAND /usr/bin/python3 "${ROOT}/tools/generate_firmware_catalog.py"
        --target c3 --output "${CMAKE_CURRENT_BINARY_DIR}/refinement_catalog.c"
    DEPENDS "${ROOT}/assets/generated/manifest.json")
add_executable(check_ui_refinement
    "${ROOT}/tests/check_ui_refinement.c"
    "${ROOT}/tests/check_ui_refinement_main.c"
    "${ROOT}/firmware/components/katmed_images/katmed_images_reader.c"
    "${ROOT}/firmware/components/katmed_images/katmed_images_lvgl.c"
    "${ROOT}/firmware/components/katmed_images/katmed_images_hash.c"
    "${ROOT}/firmware/components/katmed_reset/katmed_reset_journal.c"
    "${CMAKE_CURRENT_BINARY_DIR}/refinement_catalog.c"
    "${UI}/navigation.c" "${UI}/clock_view.c" "${UI}/ui.c" "${UI}/morse.c" "${UI}/i18n_catalog.c" "${UI}/i18n_date.c"
    "${UI}/katmed_font_10.c" "${UI}/katmed_font_12.c"
    "${UI}/katmed_font_14.c" "${UI}/katmed_font_26.c"
    ${KATMED_I18N_FONT_SOURCES}
    "${ROOT}/firmware/components/katmed_core/katmed_core.cpp"
    "${ROOT}/firmware/components/katmed_store/katmed_store.cpp"
    "${ROOT}/firmware/components/katmed_time/katmed_time.c")
target_include_directories(check_ui_refinement PRIVATE
    "${ROOT}/tests/host_store/stubs" "${ROOT}/tests/host_main/stubs"
    "${ROOT}/firmware/boards"
    "${ROOT}/firmware/components/katmed_config_bridge/include"
    "${ROOT}/firmware/components/katmed_web/include"
    "${ROOT}/firmware/main" "${ROOT}/firmware/components/board/include"
    "${ROOT}/firmware/components/katmed_reset/include"
    "${ROOT}/firmware/components/katmed_acme/include"
    "${ROOT}/firmware/components/katmed_security/include"
    "${ROOT}/firmware/components/katmed_import/include"
    "${UI}/include" "${ROOT}/firmware/components/katmed_core/include"
    "${ROOT}/firmware/components/katmed_store/include"
    "${ROOT}/firmware/components/katmed_time/include"
    "${ROOT}/firmware/components/katmed_mesh/include"
    "${ROOT}/firmware/components/katmed_images/include"
    "${ROOT}/firmware/components/katmed_images")
target_include_directories(check_ui_refinement SYSTEM PRIVATE
    "${KATMED_MBEDTLS_SOURCE}/include"
    "${KATMED_MBEDTLS_SOURCE}/tf-psa-crypto/include"
    "${KATMED_MBEDTLS_SOURCE}/tf-psa-crypto/drivers/builtin/include")
target_compile_definitions(check_ui_refinement PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_ui_refinement PRIVATE -Wall -Wextra -Werror
    -Wno-unused-variable -ffunction-sections -fdata-sections)
target_compile_features(check_ui_refinement PRIVATE cxx_std_17)
target_link_options(check_ui_refinement PRIVATE -Wl,--gc-sections)
target_link_libraries(check_ui_refinement PRIVATE lvgl m z tfpsacrypto)
# The service regression reuses this existing real Main/UI/image fixture.
# Only the Bridge and native WiFi route need their respective host SDK stubs.
add_library(check_refinement_bridge OBJECT
    "${ROOT}/firmware/components/katmed_config_bridge/katmed_config_bridge.c")
target_include_directories(check_refinement_bridge PRIVATE
    "${ROOT}/tests/host_config_bridge/stubs"
    "${ROOT}/firmware/components/katmed_config_bridge/include"
    "${ROOT}/firmware/components/katmed_core/include")
target_compile_options(check_refinement_bridge PRIVATE -std=c11 -Wall -Wextra -Werror -pthread)
add_library(check_refinement_wifi_route OBJECT
    "${ROOT}/firmware/components/katmed_web/katmed_web_wifi.c"
    "${ROOT}/tests/host_web_upload_wifi/check_wifi_render_route.c"
    "${ROOT}/tests/host_web_upload_wifi/stubs/cJSON.c")
target_include_directories(check_refinement_wifi_route PRIVATE
    "${ROOT}/tests/host_web_upload_wifi/stubs"
    "${ROOT}/firmware/components/katmed_web/include"
    "${ROOT}/firmware/components/katmed_config_bridge/include"
    "${ROOT}/firmware/components/katmed_core/include")
target_compile_options(check_refinement_wifi_route PRIVATE
    -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections)
target_sources(check_ui_refinement PRIVATE
    $<TARGET_OBJECTS:check_refinement_bridge>
    $<TARGET_OBJECTS:check_refinement_wifi_route>)
target_link_libraries(check_ui_refinement PRIVATE pthread)
add_test(NAME wifi_render_service COMMAND check_ui_refinement wifi_render_service
    "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin")
foreach(mode IN ITEMS random save nav scroll scroll-status indices clock-menu tick)
    add_test(NAME ui_refinement_${mode} COMMAND check_ui_refinement ${mode}
        "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin")
endforeach()
foreach(format IN ITEMS "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    add_test(NAME ui_refinement_clock_${width}x${height} COMMAND check_ui_refinement clock
        "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin" ${width} ${height})
endforeach()

# Real coordinator binding for the production slideshow producer; SDK stubs only.
add_executable(check_ui_refinement_mesh
    "${ROOT}/tests/check_ui_refinement_tick.c"
    "${ROOT}/tests/check_ui_refinement_mesh.cpp"
    "${ROOT}/firmware/components/katmed_names/katmed_names.cpp"
    "${ROOT}/firmware/components/katmed_names/katmed_names_wire.cpp"
    "${ROOT}/firmware/components/katmed_mesh/katmed_mesh_wire.cpp"
    "${ROOT}/firmware/components/katmed_mesh/katmed_mesh_payload.cpp"
    "${ROOT}/firmware/components/katmed_mesh/katmed_mesh_status.cpp"
    "${ROOT}/firmware/components/katmed_mesh/katmed_mesh_session.cpp"
    "${ROOT}/firmware/components/katmed_mesh/katmed_mesh_idf.cpp"
    "${ROOT}/firmware/components/katmed_store/katmed_store.cpp"
    "${ROOT}/firmware/components/katmed_core/katmed_core.cpp"
    "${ROOT}/firmware/components/katmed_time/katmed_time.c")
get_target_property(refinement_includes check_ui_refinement INCLUDE_DIRECTORIES)
target_include_directories(check_ui_refinement_mesh PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:${ROOT}/tests/host_mesh/stubs>"
    "${ROOT}/firmware/components/katmed_names/include" ${refinement_includes})
target_compile_definitions(check_ui_refinement_mesh PRIVATE KATMED_MESH_HOST KATMED_HOST_LOCAL_PLAYBACK LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_ui_refinement_mesh PRIVATE -Wall -Wextra -Werror
    -Wno-unused-function -Wno-unused-variable -ffunction-sections -fdata-sections)
target_compile_features(check_ui_refinement_mesh PRIVATE cxx_std_17)
target_link_options(check_ui_refinement_mesh PRIVATE -Wl,--gc-sections)
target_link_libraries(check_ui_refinement_mesh PRIVATE lvgl m z -l:libcrypto.so.3)
add_test(NAME ui_refinement_real_mesh COMMAND check_ui_refinement_mesh)
add_test(NAME ui_refinement_local_playback COMMAND check_ui_refinement_mesh local-playback)
add_test(NAME ui_local_pick_retry COMMAND check_ui_refinement_mesh local-pick-retry)
add_test(NAME ui_local_only_slideshow COMMAND check_ui_refinement_mesh local-only)
add_test(NAME ui_local_image_retry COMMAND check_ui_surface local-image-retry)

# The HHMM-only keyboard uses the existing real UI/Main/Core/Store fixture.
get_target_property(hhmm_sources check_ui_refinement SOURCES)
list(REMOVE_ITEM hhmm_sources "${ROOT}/tests/check_ui_refinement.c")
add_executable(check_ui_hhmm "${ROOT}/tests/check_ui_hhmm.c" ${hhmm_sources})
get_target_property(hhmm_includes check_ui_refinement INCLUDE_DIRECTORIES)
target_include_directories(check_ui_hhmm PRIVATE ${hhmm_includes})
target_compile_definitions(check_ui_hhmm PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_ui_hhmm PRIVATE -Wall -Wextra -Werror
    -Wno-unused-variable -ffunction-sections -fdata-sections)
target_compile_features(check_ui_hhmm PRIVATE cxx_std_17)
target_link_options(check_ui_hhmm PRIVATE -Wl,--gc-sections)
target_link_libraries(check_ui_hhmm PRIVATE lvgl m z tfpsacrypto)
foreach(format IN ITEMS "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    foreach(mode IN ITEMS layout editing flow decimal)
        add_test(NAME hhmm_${mode}_${width}x${height} COMMAND check_ui_hhmm ${mode}
            "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin" ${width} ${height})
    endforeach()
endforeach()

# Host-only virtual stream used by the existing decoder/fault regressions.
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin"
    COMMAND /usr/bin/python3 "${ROOT}/tests/image_stream_fixture.py" c3
            "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/refinement_catalog.c"
            "${ROOT}/tests/image_stream_fixture.py" VERBATIM)
add_custom_target(image_stream_fixture_c3 ALL
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin")

# Alarm rectangles must agree with actual partial-frame pixel output.
get_target_property(ALARM_RENDER_SOURCES check_ui_surface SOURCES)
list(REMOVE_ITEM ALARM_RENDER_SOURCES "${ROOT}/tests/check_ui_surface.c")
add_executable(check_alarm_render "${ROOT}/tests/check_alarm_render.c" ${ALARM_RENDER_SOURCES})
get_target_property(ALARM_RENDER_INCLUDES check_ui_surface INCLUDE_DIRECTORIES)
target_include_directories(check_alarm_render PRIVATE ${ALARM_RENDER_INCLUDES})
target_compile_definitions(check_alarm_render PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_alarm_render PRIVATE -Wall -Wextra -Werror)
target_compile_features(check_alarm_render PRIVATE cxx_std_17)
target_sources(check_alarm_render PRIVATE
    "${ROOT}/firmware/components/katmed_images/katmed_images_reader.c"
    "${ROOT}/firmware/components/katmed_images/katmed_images_lvgl.c"
    "${ROOT}/firmware/components/katmed_images/katmed_images_hash.c"
    "${CMAKE_CURRENT_BINARY_DIR}/refinement_catalog.c")
get_target_property(ALARM_REAL_INCLUDES check_ui_refinement INCLUDE_DIRECTORIES)
target_include_directories(check_alarm_render PRIVATE ${ALARM_REAL_INCLUDES})
target_link_libraries(check_alarm_render PRIVATE lvgl m z tfpsacrypto)
target_link_options(check_alarm_render PRIVATE -Wl,--wrap=malloc -Wl,--wrap=fread -Wl,--wrap=fwrite -Wl,--wrap=katmed_images_hash_start -Wl,--wrap=lv_malloc_core)
foreach(format IN ITEMS "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    add_test(NAME alarm_render_${width}x${height} COMMAND check_alarm_render ${width} ${height} "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin")
endforeach()

add_test(NAME alarm_render_c3_single80 COMMAND check_alarm_render 240 240
    "${CMAKE_CURRENT_BINARY_DIR}/c3_image_stream_fixture.bin" single80)

# Neutral, unprovisioned/no-UTC settings must save through the real main/store.
get_target_property(UNCONFIGURED_SOURCES check_settings_values SOURCES)
list(REMOVE_ITEM UNCONFIGURED_SOURCES "${ROOT}/tests/host_store/check_settings_values.c")
add_executable(check_unconfigured_settings
    "${ROOT}/tests/host_store/check_unconfigured_settings.c" ${UNCONFIGURED_SOURCES})
get_target_property(UNCONFIGURED_INCLUDES check_settings_values INCLUDE_DIRECTORIES)
target_include_directories(check_unconfigured_settings PRIVATE ${UNCONFIGURED_INCLUDES})
target_compile_definitions(check_unconfigured_settings PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
target_compile_options(check_unconfigured_settings PRIVATE -Wall -Wextra -Werror
    -Wno-unused-variable -ffunction-sections -fdata-sections)
target_compile_features(check_unconfigured_settings PRIVATE cxx_std_17)
target_link_options(check_unconfigured_settings PRIVATE -Wl,--gc-sections)
target_link_libraries(check_unconfigured_settings PRIVATE lvgl m z)
foreach(format IN ITEMS "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    foreach(mode IN ITEMS order save manual-clock)
        add_test(NAME unconfigured_${mode}_${width}x${height}
            COMMAND check_unconfigured_settings ${width} ${height} ${mode})
    endforeach()
endforeach()

# Real open-submenu projection across asynchronous accepted model changes.
foreach(format "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    add_test(NAME ui_option_sync_${width}x${height}
        COMMAND check_ui_surface option-sync ${width} ${height})
endforeach()
foreach(format "240;240" "172;320" "320;172")
    list(GET format 0 width)
    list(GET format 1 height)
    add_test(NAME ui_uat_clock_${width}x${height}
        COMMAND check_ui_surface uat-clock ${width} ${height})
    foreach(action IN ITEMS cancel back alarm rotate)
        add_test(NAME ui_uat_clock_${action}_${width}x${height}
            COMMAND check_ui_surface uat-clock ${width} ${height} ${action})
    endforeach()
    add_test(NAME ui_uat_reset_${width}x${height}
        COMMAND check_ui_surface uat-reset ${width} ${height})
    add_test(NAME ui_mesh_welcome_layout_${width}x${height}
        COMMAND check_ui_surface mesh-welcome-layout ${width} ${height})
    if(KATMED_UI_HOST_MEM34 AND NOT width EQUAL 240)
        foreach(phase IN ITEMS prepare warning)
            add_test(NAME ui_reset_small_pool_${phase}_${width}x${height}
                COMMAND check_ui_surface reset-small-pool ${width} ${height} ${phase})
        endforeach()
    endif()
endforeach()

if(KATMED_UI_HOST_MEM34)
    add_test(NAME ui_settings_rotation_scroll_c6
        COMMAND check_ui_surface settings-rotation-scroll)
    add_test(NAME ui_settings_scroll_roundtrip_c6
        COMMAND check_ui_surface settings-scroll-roundtrip)
    add_test(NAME ui_settings_scroll_roundtrip_drag_c6
        COMMAND check_ui_surface settings-scroll-roundtrip-drag)
    add_test(NAME ui_status_scroll_roundtrip_c6
        COMMAND check_ui_surface status-scroll-roundtrip)
    add_test(NAME ui_status_scroll_roundtrip_drag_c6
        COMMAND check_ui_surface status-scroll-roundtrip-drag)
    add_test(NAME ui_status_scroll_columns_c3
        COMMAND check_ui_surface status-scroll-columns-c3)
    add_test(NAME ui_reset_language_rebuild
        COMMAND check_ui_surface reset-language-rebuild)
    foreach(from RANGE 0 3)
        foreach(to RANGE 0 3)
            if(NOT from EQUAL to)
                foreach(phase IN ITEMS prepare warning)
                    add_test(NAME ui_reset_rotation_${phase}_${from}_${to}
                        COMMAND check_ui_surface reset-rotation ${from} ${to} ${phase})
                endforeach()
            endif()
        endforeach()
    endforeach()
endif()

# Startup cache work uses the target's unmodified LittleFS core on a RAM device.
set(ALARM_LFS "${ROOT}/firmware/managed_components/joltwallet__littlefs/src/littlefs")
target_sources(check_alarm_render PRIVATE "${ALARM_LFS}/lfs.c" "${ALARM_LFS}/lfs_util.c")
target_include_directories(check_alarm_render PRIVATE "${ALARM_LFS}")

# The clipped final MCU row must use a real 320x172 JPEG, not a C3 JPEG
# displayed in a landscape UI. Reuse the same production-path test and LVGL.
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/alarm_c6_catalog.c"
    COMMAND /usr/bin/python3 "${ROOT}/tools/generate_firmware_catalog.py"
        --target c6 --output "${CMAKE_CURRENT_BINARY_DIR}/alarm_c6_catalog.c"
    DEPENDS "${ROOT}/tools/generate_firmware_catalog.py"
            "${ROOT}/assets/generated/manifest.json" VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/c6_alarm_stream_fixture.bin"
    COMMAND /usr/bin/python3 "${ROOT}/tests/image_stream_fixture.py" c6
        "${CMAKE_CURRENT_BINARY_DIR}/c6_alarm_stream_fixture.bin"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/alarm_c6_catalog.c"
            "${ROOT}/tests/image_stream_fixture.py" VERBATIM)
get_target_property(ALARM_C6_SOURCES check_alarm_render SOURCES)
list(REMOVE_ITEM ALARM_C6_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/refinement_catalog.c")
add_executable(check_alarm_render_c6 ${ALARM_C6_SOURCES}
    "${CMAKE_CURRENT_BINARY_DIR}/alarm_c6_catalog.c")
foreach(property IN ITEMS INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES LINK_OPTIONS)
    get_target_property(value check_alarm_render ${property})
    set_property(TARGET check_alarm_render_c6 PROPERTY ${property} "${value}")
endforeach()
target_compile_features(check_alarm_render_c6 PRIVATE cxx_std_17)
target_compile_definitions(check_alarm_render_c6 PRIVATE KATMED_ALARM_C6_EDGE_TEST=1 CONFIG_IDF_TARGET_ESP32C6=1)
add_custom_target(alarm_c6_fixture DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/c6_alarm_stream_fixture.bin")
add_dependencies(check_alarm_render_c6 alarm_c6_fixture)
add_test(NAME alarm_render_native_c6_320x172 COMMAND check_alarm_render_c6 320 172
    "${CMAKE_CURRENT_BINARY_DIR}/c6_alarm_stream_fixture.bin")
