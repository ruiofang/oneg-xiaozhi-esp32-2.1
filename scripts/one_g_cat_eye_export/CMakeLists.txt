cmake_minimum_required(VERSION 3.16)
project(one_g_cat_eye_export LANGUAGES C CXX)

get_filename_component(repo "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(board "${repo}/main/boards/one-g-s3cam-4g-v2.1")
set(components "${repo}/managed_components")
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_LIST_DIR}/lv_conf.h" CACHE PATH "" FORCE)
add_subdirectory("${components}/lvgl__lvgl" lvgl)

# Only the host tools substitute these hardware-dependent includes.
foreach(header display/lcd_display.h display/lvgl_display/lvgl_theme.h
               esp_log.h esp_random.h settings.h wifi_station.h)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/stubs/${header}" "")
endforeach()

add_executable(render_cat_eyes render_cat_eyes.cc
    "${components}/78__xiaozhi-fonts/src/font_puhui_basic_20_4.c")
target_compile_features(render_cat_eyes PRIVATE cxx_std_17)
target_include_directories(render_cat_eyes PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/stubs" "${board}")
target_link_libraries(render_cat_eyes PRIVATE lvgl::lvgl)

# Optional regression test with the same LVGL renderer as the exported eyes.
add_executable(test_wifi_address EXCLUDE_FROM_ALL "${board}/tests/wifi_address_host_test.cc"
    "${components}/78__xiaozhi-fonts/src/font_puhui_basic_20_4.c")
target_compile_definitions(test_wifi_address PRIVATE BUILTIN_TEXT_FONT=font_puhui_basic_20_4)
target_compile_features(test_wifi_address PRIVATE cxx_std_17)
target_include_directories(test_wifi_address PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/stubs" "${board}")
target_link_libraries(test_wifi_address PRIVATE lvgl::lvgl)
