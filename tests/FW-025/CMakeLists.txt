get_filename_component(eyes_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_executable(eyes_test display_test.cpp engine_test.cpp reference_test.cpp style_test.cpp
                         text_test.cpp timing_test.cpp)
target_include_directories(eyes_test SYSTEM PRIVATE "${eyes_repo}/third_party/doctest")
target_link_libraries(eyes_test PRIVATE mikrobi::ui_eyes mikrobi_desktop mikrobi_board
    platform_test_main)
include("${eyes_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(eyes_test TEST_PREFIX "eyes::" PROPERTIES TIMEOUT 180)
