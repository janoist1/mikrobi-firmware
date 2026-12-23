include("${repo}/third_party/doctest/doctest.cmake")

# The synthetic peer uses the vendored codec directly, so that it never shares the robot's wrapper.
add_library(sim_peer STATIC synthetic_server.cpp synthetic_server.hpp websocket.cpp websocket.hpp)
target_include_directories(sim_peer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sim_peer PUBLIC mikrobi::wire PRIVATE opus_subset)

add_library(sim_test_main STATIC main.cpp)
target_link_libraries(sim_test_main PRIVATE mikrobi::contract)
target_include_directories(sim_test_main SYSTEM PRIVATE "${repo}/third_party/doctest")

add_executable(sim_test robot_test.cpp outcome_test.cpp failure_test.cpp input_test.cpp
    limits_test.cpp stall_test.cpp sim.hpp memory_network.hpp)
target_include_directories(sim_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_link_libraries(sim_test PRIVATE sim_test_main sim_peer host_app host_platform
    mikrobi_desktop mikrobi_board)
doctest_discover_tests(sim_test TEST_PREFIX "sim::" PROPERTIES TIMEOUT 60)

# These cases open loopback sockets and start the robot as a child process.
add_executable(sim_process_test process_test.cpp)
target_include_directories(sim_process_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_compile_definitions(sim_process_test PRIVATE
    MIKROBI_SIM_BINARY="$<TARGET_FILE:mikrobi_sim>")
target_link_libraries(sim_process_test PRIVATE sim_test_main tls_peer sim_peer host_platform)
add_dependencies(sim_process_test mikrobi_sim)
# Always type-check the key test, like the console itself. It runs only with SDL.
add_library(sim_console_case OBJECT console_test.cpp sim.hpp memory_network.hpp)
target_include_directories(sim_console_case SYSTEM PRIVATE "${repo}/third_party/doctest"
    "${repo}/third_party/sdl3/include")
target_link_libraries(sim_console_case PRIVATE sim_peer host_app host_platform)
if(MIKROBI_HOST_SDL)
    target_compile_definitions(sim_process_test PRIVATE
        MIKROBI_SIM_SDL_BINARY="$<TARGET_FILE:mikrobi_sim_sdl>")
    add_dependencies(sim_process_test mikrobi_sim_sdl)

    add_executable(sim_console_test $<TARGET_OBJECTS:sim_console_case>
        $<TARGET_OBJECTS:app_sdl_console>)
    target_link_libraries(sim_console_test PRIVATE sim_test_main sim_peer host_app host_platform
        host_audio_sdl mikrobi_desktop_sdl)
    doctest_discover_tests(sim_console_test TEST_PREFIX "sim_console::" PROPERTIES TIMEOUT 60)
endif()
doctest_discover_tests(sim_process_test TEST_PREFIX "sim_process::" PROPERTIES TIMEOUT 60)
