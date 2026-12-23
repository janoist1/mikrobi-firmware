# Host and target share this registration. Paths in SOURCES are relative to the
# leaf directory, and DEPENDS names other portable targets.
function(mikrobi_component)
    cmake_parse_arguments(PARSE_ARGV 0 component "" "NAME" "SOURCES;DEPENDS")
    if(NOT "${component_NAME}" MATCHES "^[A-Za-z0-9_.+-]+$" OR TARGET "${component_NAME}"
       OR component_UNPARSED_ARGUMENTS OR component_NAME IN_LIST component_DEPENDS)
        message(FATAL_ERROR "Invalid portable component registration")
    endif()
    # The ESP-IDF project has targets of these names, which only the T25S build would notice.
    if(component_NAME MATCHES "^(app|flash|monitor|size|bootloader|menuconfig)$")
        message(FATAL_ERROR "ESP-IDF owns the target name ${component_NAME}")
    endif()

    if(component_SOURCES)
        foreach(source IN LISTS component_SOURCES)
            cmake_path(ABSOLUTE_PATH source NORMALIZE)
            cmake_path(RELATIVE_PATH source BASE_DIRECTORY "${repo}")
            set_property(GLOBAL APPEND PROPERTY mikrobi_registered_sources "${source}")
        endforeach()
        add_library(${component_NAME} STATIC ${component_SOURCES})
        target_compile_options(${component_NAME} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti>)
        set(visibility PUBLIC)
    else()
        add_library(${component_NAME} INTERFACE)
        set(visibility INTERFACE)
    endif()

    add_library(mikrobi::${component_NAME} ALIAS ${component_NAME})
    set_property(GLOBAL APPEND PROPERTY mikrobi_components ${component_NAME})
    target_include_directories(${component_NAME} ${visibility} "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(component_DEPENDS)
        list(TRANSFORM component_DEPENDS PREPEND "mikrobi::")
        target_link_libraries(${component_NAME} ${visibility} ${component_DEPENDS})
    endif()
endfunction()

function(mikrobi_check_portable_sources manifest)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    file(STRINGS "${manifest}" frozen)
    get_property(registered GLOBAL PROPERTY mikrobi_registered_sources)
    list(SORT frozen)
    list(SORT registered)
    if(NOT "${frozen}" STREQUAL "${registered}")
        message(FATAL_ERROR
            "Portable source manifest differs from registered sources\n"
            "  Manifest: ${frozen}\n  Registered: ${registered}")
    endif()
endfunction()

# Every leaf below components/, checked against the frozen source list.
function(mikrobi_add_portable_core)
    file(GLOB_RECURSE leaves RELATIVE "${repo}" CONFIGURE_DEPENDS
        "${repo}/components/CMakeLists.txt")
    list(SORT leaves)
    foreach(leaf IN LISTS leaves)
        get_filename_component(directory "${leaf}" DIRECTORY)
        add_subdirectory("${repo}/${directory}" "${directory}")
    endforeach()

    # Keep the original portable quality fixture available for the FW-049 regressions.
    mikrobi_component(NAME gate_smoke SOURCES "${repo}/components/gate_smoke/gate_smoke.cpp" DEPENDS)
    target_include_directories(gate_smoke PUBLIC "${repo}/components/gate_smoke")
    mikrobi_check_portable_sources("${repo}/components/portable_sources.txt")
endfunction()
