get_filename_component(ports_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Threads REQUIRED)
add_executable(ports_test audio_port_test.cpp display_port_test.cpp button_port_test.cpp
    front_test.cpp remote_voice_test.cpp build_name_test.cpp)
target_include_directories(ports_test SYSTEM PRIVATE "${ports_repo}/third_party/doctest")
target_include_directories(ports_test PRIVATE "${ports_repo}/tests" "${ports_repo}/tests/FW-061")
target_link_libraries(ports_test PRIVATE mikrobi::board_ports mikrobi_board platform_test_main
    Threads::Threads)
include("${ports_repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(ports_test TEST_PREFIX "ports::" PROPERTIES TIMEOUT 60)

# The whole robot on spies, next to the sim.
add_executable(board_robot_test board_robot_test.cpp codec_test.cpp cue_test.cpp marks_test.cpp
    sim_trace.cpp token_test.cpp tools_test.cpp wake_test.cpp)
target_include_directories(board_robot_test SYSTEM PRIVATE "${ports_repo}/third_party/doctest")
target_include_directories(board_robot_test PRIVATE "${ports_repo}/tests" "${ports_repo}/tests/FW-061")
target_link_libraries(board_robot_test PRIVATE mikrobi::board_ports mikrobi_board sim_peer host_app
    host_platform platform_test_main Threads::Threads)
doctest_discover_tests(board_robot_test TEST_PREFIX "board_robot::" PROPERTIES TIMEOUT 60)
