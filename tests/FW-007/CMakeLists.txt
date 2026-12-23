find_package(Threads REQUIRED)
add_executable(diagnostics_test main.cpp command_test.cpp recorder_test.cpp report_test.cpp)
target_include_directories(diagnostics_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_compile_definitions(diagnostics_test PRIVATE
    REPORT_FILE="${CMAKE_CURRENT_SOURCE_DIR}/report.txt")
target_link_libraries(diagnostics_test PRIVATE mikrobi::diagnostics Threads::Threads)
include("${repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(diagnostics_test TEST_PREFIX "diagnostics::" PROPERTIES TIMEOUT 60)
