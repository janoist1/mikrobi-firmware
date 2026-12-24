get_filename_component(health_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Threads REQUIRED)
add_executable(update_health_test boot_test.cpp hand_back_test.cpp journal_test.cpp trial_test.cpp
    "${health_repo}/tests/harness/model/release.cpp")
target_include_directories(update_health_test SYSTEM PRIVATE "${health_repo}/third_party/doctest")
target_include_directories(update_health_test PRIVATE "${health_repo}/tests/harness")
target_compile_definitions(update_health_test PRIVATE
    RELEASE_VECTORS="${CMAKE_BINARY_DIR}/release-vectors.txt")
# The vectors are projected for the harness, which owns the rule.
add_dependencies(update_health_test harness_test)
target_link_libraries(update_health_test PRIVATE mikrobi::update_health mikrobi::board mikrobi::power
    platform_test_main Threads::Threads)
include("${health_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(update_health_test TEST_PREFIX "update_health::" PROPERTIES TIMEOUT 20)
