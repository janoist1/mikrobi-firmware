cmake_minimum_required(VERSION 3.24)
# Record the same SDK in the compile database that AppleClang uses to build.
if(CMAKE_HOST_APPLE)
    set(CMAKE_OSX_SYSROOT macosx CACHE STRING "Host macOS SDK")
endif()
project(mikrobi_host LANGUAGES C CXX)
if(COMMAND cmake_file_api)
    cmake_file_api(QUERY API_VERSION 1 CODEMODEL 2)
endif()

include(CTest)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Shadowing and implicit conversions are worth catching in the portable core.
add_compile_options(-Wall -Wextra -Werror -Wshadow -Wconversion -Werror=trigraphs)
set(MIKROBI_SANITIZER "" CACHE STRING "Host sanitizer list")
if(MIKROBI_SANITIZER)
    add_compile_options("-fsanitize=${MIKROBI_SANITIZER}" -fno-sanitize-recover=all
                        -fno-omit-frame-pointer)
    add_link_options("-fsanitize=${MIKROBI_SANITIZER}")
endif()

get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(manifest "${repo}/components/portable_sources.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
file(STRINGS "${manifest}" portable_sources)
list(TRANSFORM portable_sources PREPEND "${repo}/")
add_library(gate_smoke STATIC ${portable_sources})
target_include_directories(gate_smoke PUBLIC "${repo}/components/gate_smoke")

target_compile_options(gate_smoke PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti>)

if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    add_executable(gate_smoke_test "${repo}/tests/quality/gate_smoke_test.cpp")
    target_include_directories(gate_smoke_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(gate_smoke_test PRIVATE gate_smoke Threads::Threads)
    include("${repo}/third_party/doctest/doctest.cmake")
    doctest_discover_tests(gate_smoke_test PROPERTIES TIMEOUT 20)
endif()
