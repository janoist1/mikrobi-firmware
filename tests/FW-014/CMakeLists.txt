get_filename_component(boot_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_executable(boot_test main.cpp boot_test.cpp)
target_include_directories(boot_test SYSTEM PRIVATE "${boot_repo}/third_party/doctest")
target_link_libraries(boot_test PRIVATE mikrobi::ui_boot mikrobi::resources mikrobi_desktop
    mikrobi_board)
include("${boot_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(boot_test TEST_PREFIX "boot::" PROPERTIES TIMEOUT 20)
