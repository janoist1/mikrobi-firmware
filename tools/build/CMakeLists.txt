# The portable core as plain static libraries, through the same leaf registration as the host.
get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include("${repo}/host/cmake/portable.cmake")
include("${repo}/host/cmake/board.cmake")
idf_build_get_property(python PYTHON)
mikrobi_board("${python}" "${MIKROBI_BOARD}")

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
# S32C1I fails on PSRAM addresses, so with PSRAM the SDK replaces atomic read-modify-write by
# functions that never sleep, and the compiler no longer calls atomics lock-free. In internal RAM
# they use the instruction. In PSRAM they take a spinlock that a plain store ignores, so a store
# can be lost. Rule: an atomic object lives in internal RAM only.
if(CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND)
    target_compile_definitions(resources PUBLIC MIKROBI_SDK_ATOMICS)
endif()
get_property(components GLOBAL PROPERTY mikrobi_components)
add_subdirectory(wake)
# For the link order only: the SDK's C++ runtime and atomics come after the core that uses them.
foreach(component IN LISTS components)
    target_link_libraries(${component} INTERFACE $<LINK_ONLY:idf::cxx> $<LINK_ONLY:idf::esp_libc>)
endforeach()
idf_component_get_property(main_library main COMPONENT_LIB)
target_link_libraries(${main_library} PRIVATE ${components} mikrobi_board
    wake_tflm wake_front_end)
