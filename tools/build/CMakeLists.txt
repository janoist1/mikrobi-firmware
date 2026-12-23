# The portable core as plain static libraries, through the same leaf registration as the host.
get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include("${repo}/host/cmake/portable.cmake")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Code generation follows the SDK profile. SDK warnings, definitions and include paths stay out.
# These are variables because the Opus target replaces its directory compile options.
foreach(language C CXX)
    idf_build_get_property(shared COMPILE_OPTIONS)
    idf_build_get_property(own ${language}_COMPILE_OPTIONS)
    set(options ${shared} ${own})
    list(FILTER options INCLUDE REGEX "^-[Ofgm]")
    list(JOIN options " " options)
    string(APPEND CMAKE_${language}_FLAGS " ${options}")
endforeach()
add_compile_options(-Wall -Wextra -Werror -Wshadow -Wconversion -Werror=trigraphs)
if(NOT CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_ENABLE)
    add_compile_definitions(NDEBUG) # As in host-release.
endif()

mikrobi_add_portable_core()
get_property(components GLOBAL PROPERTY mikrobi_components)
idf_component_get_property(main_library main COMPONENT_LIB)
target_link_libraries(${main_library} PRIVATE ${components})
