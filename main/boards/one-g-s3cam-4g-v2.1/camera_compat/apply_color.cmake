# SPDX-License-Identifier: Apache-2.0
# Run after project() has created the IDF component targets. The original
# component's include paths/defines/options remain attached to its target.
set(_one_g_gc2145_profile_dir "${CMAKE_CURRENT_LIST_DIR}/color_profile")
function(one_g_apply_gc2145_color_profile)
    if(NOT CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1 OR NOT CONFIG_CAMERA_GC2145 OR
       NOT (CONFIG_ONE_G_CAMERA_AUTO_DETECT OR CONFIG_ONE_G_CAMERA_FIXED_GC2145) OR
       NOT IDF_TARGET STREQUAL "esp32s3")
        return()
    endif()

    idf_build_get_property(component_names BUILD_COMPONENTS)
    if("espressif__esp_cam_sensor" IN_LIST component_names)
        set(sensor_component espressif__esp_cam_sensor)
    elseif("esp_cam_sensor" IN_LIST component_names)
        set(sensor_component esp_cam_sensor)
    else()
        message(FATAL_ERROR "ONE-G GC2145 color profile: esp_cam_sensor component is missing")
    endif()
    idf_component_get_property(sensor_lib "${sensor_component}" COMPONENT_LIB)
    idf_component_get_property(sensor_dir "${sensor_component}" COMPONENT_DIR)
    if(NOT TARGET "${sensor_lib}")
        message(FATAL_ERROR "ONE-G GC2145 color profile: sensor target is missing")
    endif()

    set(profile_dir "${_one_g_gc2145_profile_dir}")
    set(original "${sensor_dir}/sensors/gc2145/gc2145.c")
    set(original_settings "${sensor_dir}/sensors/gc2145/private_include/gc2145_settings.h")
    set(output_dir "${CMAKE_BINARY_DIR}/one_g_camera_color/gc2145")
    set(replacement "${output_dir}/gc2145.c")
    get_target_property(sensor_sources "${sensor_lib}" SOURCES)
    set(replaced_count 0)
    set(patched_sources)
    foreach(source IN LISTS sensor_sources)
        get_filename_component(source_absolute "${source}" ABSOLUTE BASE_DIR "${sensor_dir}")
        if(source_absolute STREQUAL replacement)
            message(FATAL_ERROR "ONE-G GC2145 color profile: replacement is already registered")
        elseif(source_absolute STREQUAL original)
            list(APPEND patched_sources "${replacement}")
            math(EXPR replaced_count "${replaced_count} + 1")
        else()
            list(APPEND patched_sources "${source}")
        endif()
    endforeach()
    if(NOT replaced_count EQUAL 1)
        message(FATAL_ERROR "ONE-G GC2145 color profile: expected one original source, found ${replaced_count}")
    endif()

    if(NOT PYTHON)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(PYTHON "${Python3_EXECUTABLE}")
    endif()
    # Re-run configure when either source or reference changes; the generator
    # checks exact SHA256 values before writing anything to the build directory.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${original}" "${original_settings}" "${profile_dir}/generate.py"
        "${profile_dir}/gc2145_reference_awb.inc"
        "${profile_dir}/gc2145_reference_cc.inc")
    execute_process(
        COMMAND "${PYTHON}" "${profile_dir}/generate.py"
            --component-dir "${sensor_dir}" --output-dir "${output_dir}"
        RESULT_VARIABLE profile_result
        OUTPUT_VARIABLE profile_output
        ERROR_VARIABLE profile_error)
    if(NOT profile_result EQUAL 0)
        message(FATAL_ERROR "${profile_error}")
    endif()
    set_property(TARGET "${sensor_lib}" PROPERTY SOURCES "${patched_sources}")
    string(STRIP "${profile_output}" profile_output)
    message(STATUS "${profile_output}")
endfunction()

one_g_apply_gc2145_color_profile()
