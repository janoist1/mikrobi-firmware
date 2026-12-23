add_library(host_audio STATIC audio.cpp wav.cpp audio.hpp stream.hpp wav.hpp)
target_include_directories(host_audio PUBLIC "${repo}/host")
target_link_libraries(host_audio PUBLIC mikrobi::audio_stream mikrobi::hal mikrobi::contract)

add_library(host_audio_sdl_object OBJECT sdl.cpp sdl.hpp)
target_include_directories(host_audio_sdl_object SYSTEM PRIVATE "${repo}/third_party/sdl3/include")
target_link_libraries(host_audio_sdl_object PRIVATE host_audio)

if(MIKROBI_HOST_SDL)
    add_library(host_audio_sdl STATIC $<TARGET_OBJECTS:host_audio_sdl_object>)
    target_link_libraries(host_audio_sdl PUBLIC host_audio SDL3::SDL3)
endif()

if(BUILD_TESTING)
    add_executable(audio_test "${repo}/tests/FW-059/main.cpp"
                              "${repo}/tests/FW-059/audio_test.cpp"
                              "${repo}/tests/FW-059/wav_test.cpp")
    target_include_directories(audio_test SYSTEM PRIVATE "${repo}/third_party/doctest")
    target_link_libraries(audio_test PRIVATE host_audio)
    doctest_discover_tests(audio_test TEST_PREFIX "audio::" PROPERTIES TIMEOUT 20)
endif()
