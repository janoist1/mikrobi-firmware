# The board facts of this build. Host and target share this. It writes the constants of the selected
# profile, and of any OTHERS, and adds them as `mikrobi_board`. Only adapters, compositions and
# tests may link it: portable components take what they need as arguments.
function(mikrobi_board python selected)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/board")
    # At configure time, because the static analysis runs before the build. tools/gates/toolchain.py
    # approves exactly this command. It fetches nothing.
    execute_process(COMMAND "${python}" -I "${repo}/tools/build/board.py" "${output}" "${selected}"
        ${ARGN} RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "No constants for the board ${selected}")
    endif()
    foreach(name IN ITEMS "${selected}" ${ARGN})
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${repo}/tools/build/board.py" "${repo}/profiles/boards/${name}.toml")
    endforeach()
    add_library(mikrobi_board INTERFACE)
    target_include_directories(mikrobi_board INTERFACE "${output}")
endfunction()
