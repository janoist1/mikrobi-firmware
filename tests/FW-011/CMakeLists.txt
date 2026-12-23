get_filename_component(driver_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Threads REQUIRED)
add_executable(audio_driver_test capture_test.cpp duplex_test.cpp es8388_test.cpp playback_test.cpp)
target_include_directories(audio_driver_test SYSTEM PRIVATE "${driver_repo}/third_party/doctest")
target_include_directories(audio_driver_test PRIVATE "${driver_repo}/tests/FW-061")
target_link_libraries(audio_driver_test PRIVATE mikrobi::audio_driver mikrobi_board platform_test_main
    Threads::Threads)
include("${driver_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(audio_driver_test TEST_PREFIX "audio_driver::" PROPERTIES TIMEOUT 20)
