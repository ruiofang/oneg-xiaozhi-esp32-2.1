# Build the ONE-G provisioning variant without modifying the managed component.
function(one_g_apply_wifi_portal compat_dir)
    if(NOT CONFIG_BOARD_TYPE_ONE_G_S3CAM_4G_V2_1)
        return()
    endif()
    idf_component_get_property(wifi_lib 78__esp-wifi-connect COMPONENT_LIB)
    idf_component_get_property(wifi_dir 78__esp-wifi-connect COMPONENT_DIR)
    idf_build_get_property(python PYTHON)
    idf_build_get_property(idf_path IDF_PATH)
    set(original "${wifi_dir}/wifi_configuration_ap.cc")
    set(station_original "${wifi_dir}/wifi_station.cc")
    set(output "${CMAKE_BINARY_DIR}/one_g_wifi_portal")
    set(replacement "${output}/wifi_configuration_ap.cc")
    set(station_replacement "${output}/wifi_station.cc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${original}" "${station_original}" "${compat_dir}/patch_portal.py")
    execute_process(COMMAND "${python}" "${compat_dir}/patch_portal.py"
        --source "${original}" --output "${replacement}"
        RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "ONE-G Wi-Fi provisioning patch failed: ${error}")
    endif()
    execute_process(COMMAND "${python}" "${compat_dir}/patch_portal.py"
        --station --source "${station_original}" --output "${station_replacement}"
        RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "ONE-G Wi-Fi station patch failed: ${error}")
    endif()
    get_target_property(sources "${wifi_lib}" SOURCES)
    set(patched_sources)
    set(replaced_count 0)
    foreach(source IN LISTS sources)
        get_filename_component(source_absolute "${source}" ABSOLUTE BASE_DIR "${wifi_dir}")
        if(source_absolute STREQUAL original)
            list(APPEND patched_sources "${replacement}")
            math(EXPR replaced_count "${replaced_count} + 1")
        elseif(source_absolute STREQUAL station_original)
            list(APPEND patched_sources "${station_replacement}")
            math(EXPR replaced_count "${replaced_count} + 1")
        else()
            list(APPEND patched_sources "${source}")
        endif()
    endforeach()
    if(NOT replaced_count EQUAL 2)
        message(FATAL_ERROR "ONE-G Wi-Fi: expected wifi_configuration_ap.cc and wifi_station.cc")
    endif()
    set_property(TARGET "${wifi_lib}" PROPERTY SOURCES "${patched_sources}")
    target_include_directories("${wifi_lib}" PRIVATE "${compat_dir}")
    set(ONE_G_WAKE_WORD_TAB_HIDDEN "hidden")
    if(CONFIG_USE_CUSTOM_WAKE_WORD)
        set(ONE_G_WAKE_WORD_TAB_HIDDEN "")
    endif()
    configure_file("${compat_dir}/../wifi_configuration.html" "${output}/one_g_provisioning.html" @ONLY)
    set(page_asm "${output}/one_g_provisioning.html.S")
    execute_process(COMMAND "${CMAKE_COMMAND}"
        -D "DATA_FILE=${output}/one_g_provisioning.html"
        -D "SOURCE_FILE=${page_asm}" -D "FILE_TYPE=TEXT"
        -P "${idf_path}/tools/cmake/scripts/data_file_embed_asm.cmake"
        RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "ONE-G Wi-Fi portal encoding failed: ${error}")
    endif()
    target_sources("${wifi_lib}" PRIVATE "${page_asm}")
    # Keep provisioning exactly as before. Only the separate runtime controller uses gzip.
    set(control "${output}/one_g_control.html")
    configure_file("${compat_dir}/../one_g_control.html" "${control}" COPYONLY)
    execute_process(COMMAND "${python}" -c
        "import gzip,pathlib,sys; p=pathlib.Path(sys.argv[1]); p.with_suffix('.html.gz').write_bytes(gzip.compress(p.read_bytes(), mtime=0))"
        "${control}" RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "ONE-G remote page compression failed")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}"
        -D "DATA_FILE=${control}.gz" -D "SOURCE_FILE=${control}.gz.S" -D "FILE_TYPE=BINARY"
        -P "${idf_path}/tools/cmake/scripts/data_file_embed_asm.cmake"
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "ONE-G remote page encoding failed")
    endif()
    target_sources("${wifi_lib}" PRIVATE "${control}.gz.S")
endfunction()

one_g_apply_wifi_portal("${CMAKE_CURRENT_LIST_DIR}")
