# Share the oracle translation unit and the projected vectors.
function(register_session_tests)
    set(dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    set(extra "${CMAKE_CURRENT_BINARY_DIR}/recognition.txt")
    add_custom_command(OUTPUT "${extra}"
        COMMAND "${repo}/.venv/bin/python" -I "${dir}/recognition.py" "${extra}"
        DEPENDS "${dir}/recognition.py" ${device_cases} "${repo}/tests/FW-050/coverage.json" VERBATIM)
    target_sources(harness_test PRIVATE "${dir}/adapter.cpp" "${dir}/turn_test.cpp"
                   "${dir}/deadline_test.cpp" "${dir}/abort_test.cpp"
                   "${dir}/identity_test.cpp" "${extra}")
    target_compile_definitions(harness_test PRIVATE RECOGNITION_VECTORS="${extra}")
    target_link_libraries(harness_test PRIVATE mikrobi::session)
endfunction()
