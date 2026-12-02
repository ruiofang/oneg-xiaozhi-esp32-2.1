# For more information about build system see
# https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/build-system.html
# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

set(PROJECT_VER "2.1.2")

# Add this line to disable the specific warning
add_compile_options(-Wno-missing-field-initializers)

include("$ENV{IDF_PATH}/tools/cmake/project.cmake")
project(xiaozhi)

# Register esp_image_effects' search path with CMake so it quotes spaces.
function(fix_esp_image_effects_link_directory)
    if(NOT TARGET idf::espressif__esp_image_effects)
        return()
    endif()
    idf_component_get_property(image_effects_lib espressif__esp_image_effects COMPONENT_LIB)
    idf_component_get_property(image_effects_dir espressif__esp_image_effects COMPONENT_DIR)
    get_target_property(link_libraries "${image_effects_lib}" INTERFACE_LINK_LIBRARIES)
    foreach(link_library IN LISTS link_libraries)
        string(FIND "${link_library}" "-L ${image_effects_dir}/lib/" prefix_position)
        if(prefix_position EQUAL 0)
            string(SUBSTRING "${link_library}" 3 -1 library_dir)
            list(REMOVE_ITEM link_libraries "${link_library}")
            set_property(TARGET "${image_effects_lib}" PROPERTY INTERFACE_LINK_LIBRARIES "${link_libraries}")
            target_link_directories("${image_effects_lib}" INTERFACE "${library_dir}")
            break()
        endif()
    endforeach()
endfunction()
fix_esp_image_effects_link_directory()

# ESP-IDF 5.5 exports default-only definitions as blank IDE controls.
idf_build_get_property(kconfig_menus SDKCONFIG_JSON_MENUS)
idf_build_get_property(idf_python PYTHON)
set(filter_kconfig_menus "${CMAKE_CURRENT_LIST_DIR}/scripts/firmware_build/filter_kconfig_menus.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${filter_kconfig_menus}")
execute_process(
    COMMAND "${idf_python}" "${filter_kconfig_menus}" "${kconfig_menus}"
    RESULT_VARIABLE filter_kconfig_result)
if(NOT filter_kconfig_result STREQUAL "0")
    message(FATAL_ERROR "Failed to filter the generated Kconfig menus")
endif()
add_custom_command(TARGET menuconfig POST_BUILD
    COMMAND "${idf_python}" "${filter_kconfig_menus}" "${kconfig_menus}"
    VERBATIM)

# Apply the board's sensor selection and ESP-IDF 5.5.2 DVP DMA backport.
include(main/boards/one-g-s3cam-4g-v2.1/camera_compat/apply.cmake)

# Use the board reference AWB/CC calibration in the GC2145 SVGA init table.
include(main/boards/one-g-s3cam-4g-v2.1/camera_compat/apply_color.cmake)

# Recover supported ONE-G modems when only the ESP32 is reflashed/restarted.
include(main/boards/common/ml307_compat/apply.cmake)

include(main/boards/one-g-s3cam-4g-v2.1/wifi_compat/apply.cmake)
