# The target adapter shares this registration signature. Paths in SOURCES are
# relative to components/NAME, and DEPENDS names other portable components.
function(mikrobi_component)
    cmake_parse_arguments(PARSE_ARGV 0 component "" "NAME" "SOURCES;DEPENDS")
    if(NOT component_NAME OR component_UNPARSED_ARGUMENTS
       OR component_NAME IN_LIST component_DEPENDS)
        message(FATAL_ERROR "Invalid portable component registration")
    endif()

    set(directory "${repo}/components/${component_NAME}")
    if(component_SOURCES)
        list(TRANSFORM component_SOURCES PREPEND "components/${component_NAME}/")
        set_property(GLOBAL APPEND PROPERTY mikrobi_registered_sources ${component_SOURCES})
        list(TRANSFORM component_SOURCES PREPEND "${repo}/")
        add_library(${component_NAME} STATIC ${component_SOURCES})
        target_compile_options(${component_NAME} PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti>)
        set(visibility PUBLIC)
    else()
        add_library(${component_NAME} INTERFACE)
        set(visibility INTERFACE)
    endif()

    add_library(mikrobi::${component_NAME} ALIAS ${component_NAME})
    target_include_directories(${component_NAME} ${visibility} "${directory}/include")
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
