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
    add_compile_definitions(MIKROBI_SANITIZED)
    add_link_options("-fsanitize=${MIKROBI_SANITIZER}")
endif()

get_filename_component(repo "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
include(cmake/portable.cmake)
file(GLOB_RECURSE leaves RELATIVE "${repo}" CONFIGURE_DEPENDS
    "${repo}/components/CMakeLists.txt")
list(SORT leaves)
foreach(leaf IN LISTS leaves)
    get_filename_component(directory "${leaf}" DIRECTORY)
    add_subdirectory("${repo}/${directory}" "${directory}")
endforeach()

# Keep the original portable quality fixture available for the FW-049 regressions.
mikrobi_component(NAME gate_smoke SOURCES ../components/gate_smoke/gate_smoke.cpp DEPENDS)
target_include_directories(gate_smoke PUBLIC "${repo}/components/gate_smoke")
mikrobi_check_portable_sources("${repo}/components/portable_sources.txt")

if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    add_executable(gate_smoke_test "${repo}/tests/quality/gate_smoke_test.cpp")
    target_include_directories(gate_smoke_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(gate_smoke_test PRIVATE gate_smoke Threads::Threads)
    include("${repo}/third_party/doctest/doctest.cmake")
    doctest_discover_tests(gate_smoke_test PROPERTIES TIMEOUT 20)

    add_executable(hal_test "${repo}/tests/FW-058/hal_test.cpp"
                            "${repo}/tests/FW-058/ownership_test.cpp"
                            "${repo}/tests/FW-058/port_contracts_test.cpp"
                            "${repo}/tests/FW-058/main.cpp")
    target_include_directories(hal_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(hal_test PRIVATE mikrobi::hal mikrobi::contract)
    doctest_discover_tests(hal_test TEST_PREFIX "hal::" PROPERTIES TIMEOUT 20)

    set(platform_tests "${repo}/tests/FW-061")
    add_library(platform_test_main STATIC "${platform_tests}/allocation.cpp" "${platform_tests}/main.cpp")
    target_include_directories(platform_test_main SYSTEM PRIVATE "${repo}/third_party/doctest")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND MIKROBI_SANITIZER STREQUAL "thread")
        target_compile_definitions(platform_test_main PRIVATE MIKROBI_TEST_WRAPS_NEW)
        target_link_options(platform_test_main INTERFACE "LINKER:--wrap=_Znwm,--wrap=_ZnwmRKSt9nothrow_t")
    endif()
    add_executable(platform_test "${platform_tests}/allocation_test.cpp" "${platform_tests}/ble_test.cpp" "${platform_tests}/commit_test.cpp"
                                 "${platform_tests}/contract_test.cpp" "${platform_tests}/core_test.cpp"
                                 "${platform_tests}/doubles_test.cpp"
                                 "${platform_tests}/flash_test.cpp" "${platform_tests}/root_test.cpp")
    target_include_directories(platform_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(platform_test PRIVATE host_platform mikrobi_desktop platform_test_main Threads::Threads)
    doctest_discover_tests(platform_test TEST_PREFIX "platform::" PROPERTIES TIMEOUT 60)

    set(harness "${repo}/tests/harness")
    set(release_cases "${harness}/contract/services/vectors/release.json")
    set(wire "${harness}/contract/v1/vectors")
    file(GLOB device_cases CONFIGURE_DEPENDS "${wire}/*.json")
    set(resume_vectors "${CMAKE_CURRENT_BINARY_DIR}/resume-vectors.txt")
    set(turn_vectors "${CMAKE_CURRENT_BINARY_DIR}/turn-vectors.txt")
    set(projection "${repo}/tests/FW-050/vectors.py")
    set(release_vectors "${CMAKE_CURRENT_BINARY_DIR}/release-vectors.txt")
    add_custom_command(OUTPUT "${release_vectors}" "${turn_vectors}" "${resume_vectors}"
        COMMAND "${repo}/.venv/bin/python" -I "${projection}" "${release_cases}" "${release_vectors}"
            "${wire}" "${turn_vectors}" "${resume_vectors}"
        DEPENDS "${projection}" "${release_cases}" ${device_cases} "${repo}/tests/FW-050/coverage.json" VERBATIM)
    add_executable(harness_test "${release_vectors}" "${turn_vectors}" "${resume_vectors}" "${repo}/tests/FW-050/vector_test.cpp"
        "${repo}/tests/FW-050/model_test.cpp" "${repo}/tests/FW-050/turn_devices.cpp"
        "${repo}/tests/FW-050/ledger.cpp"
        "${repo}/tests/FW-050/scenario_test.cpp" "${repo}/tests/FW-050/subjects.cpp"
        "${harness}/scenario.cpp" "${harness}/model/turn.cpp"
        "${harness}/model/resume.cpp" "${harness}/model/release.cpp")
    target_compile_definitions(harness_test PRIVATE TURN_VECTORS="${turn_vectors}" RESUME_VECTORS="${resume_vectors}"
        RELEASE_VECTORS="${release_vectors}")
    target_include_directories(harness_test PRIVATE "${repo}/tests" "${harness}")
    target_include_directories(harness_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(harness_test PRIVATE host_platform platform_test_main Threads::Threads)
    register_session_tests()
    doctest_discover_tests(harness_test TEST_PREFIX "harness::" PROPERTIES TIMEOUT 5)

    # These cases open loopback sockets, which some sandboxes forbid.
    add_library(tls_peer STATIC "${platform_tests}/tls_peer.cpp")
    target_include_directories(tls_peer PUBLIC "${platform_tests}")
    target_include_directories(tls_peer SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(tls_peer PUBLIC host_platform mbedtls_subset Threads::Threads)
    add_executable(socket_test "${platform_tests}/network_test.cpp" "${platform_tests}/network_time_test.cpp")
    target_include_directories(socket_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(socket_test PRIVATE host_platform platform_test_main tls_peer)
    doctest_discover_tests(socket_test TEST_PREFIX "socket::" PROPERTIES TIMEOUT 60)
endif()

option(MIKROBI_HOST_SDL "Enable SDL host drivers" OFF)
if(MIKROBI_HOST_SDL)
    find_package(SDL3 3.4.22 EXACT CONFIG REQUIRED)
endif()

if(TARGET mikrobi::hal)
    add_subdirectory(audio)
    add_subdirectory(desktop)
    add_subdirectory(platform)
    add_subdirectory(app)
endif()
