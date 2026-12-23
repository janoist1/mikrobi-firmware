add_executable(link_test main.cpp link_test.cpp loss_test.cpp settings_test.cpp time_test.cpp trust_test.cpp)
target_include_directories(link_test PRIVATE "${repo}/tests/FW-017" "${repo}/tests/FW-061")
target_include_directories(link_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_link_libraries(link_test PRIVATE mikrobi::link mikrobi::migrate_nvs mikrobi::tls mikrobi::wss
    mikrobi::wire host_platform tls_peer)
include("${repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(link_test TEST_PREFIX "link::" PROPERTIES TIMEOUT 60)
