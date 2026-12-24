get_filename_component(cues_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Threads REQUIRED)
add_executable(cues_test explicit_test.cpp tone_test.cpp voice_test.cpp)
target_include_directories(cues_test SYSTEM PRIVATE "${cues_repo}/third_party/doctest")
target_include_directories(cues_test PRIVATE "${cues_repo}/tests/FW-061")
target_link_libraries(cues_test PRIVATE mikrobi::cues_explicit mikrobi::ui_eyes host_app
    platform_test_main Threads::Threads)
include("${cues_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(cues_test TEST_PREFIX "cues::" PROPERTIES TIMEOUT 20)
