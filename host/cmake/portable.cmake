# The target adapter shares this registration signature. Paths in SOURCES are
# relative to the leaf directory, and DEPENDS names other portable targets.
function(mikrobi_component)
    cmake_parse_arguments(PARSE_ARGV 0 component "" "NAME" "SOURCES;DEPENDS")
    if(NOT "${component_NAME}" MATCHES "^[A-Za-z0-9_.+-]+$" OR TARGET "${component_NAME}"
       OR component_UNPARSED_ARGUMENTS OR component_NAME IN_LIST component_DEPENDS)
        message(FATAL_ERROR "Invalid portable component registration")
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
