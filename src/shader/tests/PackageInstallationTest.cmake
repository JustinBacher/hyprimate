# Install into a private staging root; never write to the configured prefix.
file(REMOVE_RECURSE "${staging}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "DESTDIR=${staging}"
    "${CMAKE_COMMAND}" --install "${build_dir}" --config "${config}"
    RESULT_VARIABLE install_result)
if(NOT install_result EQUAL 0)
    message(FATAL_ERROR "Shader package installation failed: ${install_result}")
endif()
execute_process(COMMAND "${test_executable}" "${staging}${shader_dir}" "${paper_staged}"
    "${liquid_staged}" "${liquid_build_dir}"
    RESULT_VARIABLE test_result)
if(NOT test_result EQUAL 0)
    file(REMOVE_RECURSE "${staging}")
    message(FATAL_ERROR "Installed shader package test failed: ${test_result}")
endif()

if(sheet_shaders)
    set(sheet_staging "${staging}-sheet")
    file(REMOVE_RECURSE "${sheet_staging}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "DESTDIR=${sheet_staging}"
        "${CMAKE_COMMAND}" --install "${build_dir}" --config "${config}" --component sheet-shaders
        RESULT_VARIABLE sheet_install_result)
    if(NOT sheet_install_result EQUAL 0)
        file(REMOVE_RECURSE "${staging}" "${sheet_staging}")
        message(FATAL_ERROR "Sheet shader component installation failed: ${sheet_install_result}")
    endif()
    execute_process(COMMAND "${test_executable}" --sheet "${sheet_staging}${shader_dir}" "${sheet_build_dir}"
        RESULT_VARIABLE sheet_test_result)
    file(REMOVE_RECURSE "${sheet_staging}")
    if(NOT sheet_test_result EQUAL 0)
        file(REMOVE_RECURSE "${staging}")
        message(FATAL_ERROR "Sheet shader package test failed: ${sheet_test_result}")
    endif()
endif()
file(REMOVE_RECURSE "${staging}")
