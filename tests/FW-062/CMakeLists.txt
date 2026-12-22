include("${repo}/third_party/doctest/doctest.cmake")

# The synthetic peer uses the vendored codec directly, so that it never shares the robot's wrapper.
add_library(sim_peer STATIC synthetic_server.cpp synthetic_server.hpp websocket.cpp websocket.hpp)
target_include_directories(sim_peer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sim_peer PUBLIC mikrobi::wire PRIVATE opus_subset)

add_executable(sim_test main.cpp robot_test.cpp failure_test.cpp input_test.cpp sim.hpp
    memory_network.hpp)
target_include_directories(sim_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_link_libraries(sim_test PRIVATE sim_peer host_app host_platform mikrobi_desktop)
doctest_discover_tests(sim_test TEST_PREFIX "sim::" PROPERTIES TIMEOUT 60)

# These cases open loopback sockets and start the robot as a child process.
add_executable(sim_process_test main.cpp process_test.cpp "${repo}/tests/FW-061/tls_peer.cpp")
target_include_directories(sim_process_test PRIVATE "${repo}/tests/FW-061")
target_include_directories(sim_process_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_compile_definitions(sim_process_test PRIVATE
    MIKROBI_SIM_BINARY="$<TARGET_FILE:mikrobi_sim>")
target_link_libraries(sim_process_test PRIVATE sim_peer host_platform mbedtls_subset
    Threads::Threads)
add_dependencies(sim_process_test mikrobi_sim)
if(MIKROBI_HOST_SDL)
    target_compile_definitions(sim_process_test PRIVATE
        MIKROBI_SIM_SDL_BINARY="$<TARGET_FILE:mikrobi_sim_sdl>")
    add_dependencies(sim_process_test mikrobi_sim_sdl)
endif()
doctest_discover_tests(sim_process_test TEST_PREFIX "sim_process::" PROPERTIES TIMEOUT 60)
