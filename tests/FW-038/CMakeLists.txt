get_filename_component(download_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Threads REQUIRED)
add_executable(update_download_test http_test.cpp manifest_test.cpp updater_test.cpp)
target_include_directories(update_download_test SYSTEM PRIVATE "${download_repo}/third_party/doctest")
target_include_directories(update_download_test PRIVATE "${download_repo}/tests/FW-009"
    "${download_repo}/tests/FW-061")
target_link_libraries(update_download_test PRIVATE mikrobi::update_download host_platform tls_peer
    mbedtls_subset platform_test_main Threads::Threads)
include("${download_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(update_download_test TEST_PREFIX "update_download::" PROPERTIES TIMEOUT 60)
