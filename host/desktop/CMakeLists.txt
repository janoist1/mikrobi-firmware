add_library(mikrobi_desktop STATIC desktop.cpp desktop.hpp)
target_link_libraries(mikrobi_desktop PUBLIC mikrobi::hal mikrobi::contract)
target_include_directories(mikrobi_desktop PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(mikrobi_desktop SYSTEM PRIVATE "${repo}/third_party/sdl3/include")

# Always type-check the thin adapter, even on machines without a video runtime.
add_library(desktop_adapter OBJECT sdl_video.cpp sdl_video.hpp)
target_link_libraries(desktop_adapter PRIVATE mikrobi_desktop)
target_include_directories(desktop_adapter SYSTEM PRIVATE "${repo}/third_party/sdl3/include")

option(MIKROBI_HOST_SDL "Build interactive SDL3 adapters" OFF)
if(MIKROBI_HOST_SDL)
    find_package(SDL3 3.4.22 EXACT CONFIG REQUIRED)
    add_library(mikrobi_desktop_sdl STATIC $<TARGET_OBJECTS:desktop_adapter>)
    target_link_libraries(mikrobi_desktop_sdl PUBLIC mikrobi_desktop SDL3::SDL3)
endif()

if(BUILD_TESTING)
    add_executable(desktop_test "${repo}/tests/FW-060/main.cpp"
                                "${repo}/tests/FW-060/desktop_test.cpp")
    target_include_directories(desktop_test SYSTEM PRIVATE "${repo}/third_party/doctest"
                                                          "${repo}/third_party/sdl3/include")
    target_link_libraries(desktop_test PRIVATE mikrobi_desktop Threads::Threads)
    doctest_discover_tests(desktop_test TEST_PREFIX "desktop::" PROPERTIES TIMEOUT 20)
endif()
