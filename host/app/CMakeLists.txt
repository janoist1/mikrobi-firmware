# FW-062 composition of the sim robot. No turn, codec or socket logic of its own.
add_library(host_app STATIC
    eyes_face.cpp eyes_face.hpp
    face.cpp face.hpp
    line.cpp line.hpp
    link.cpp link_actions.cpp link.hpp events.hpp
    media.cpp media.hpp
    options.cpp options.hpp
    robot.cpp robot.hpp
    scenario.cpp scenario.hpp
    track.cpp track.hpp)
target_include_directories(host_app PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(host_app PUBLIC host_audio mikrobi::wss mikrobi::session_limits mikrobi::wire
    mikrobi::audio_playout mikrobi::audio_history mikrobi::dsp mikrobi::opus mikrobi::hal
    mikrobi::ui_eyes mikrobi::contract)

# Always type-check the interactive devices, even on machines without SDL.
add_library(app_sdl_console OBJECT sdl_console.cpp)
target_include_directories(app_sdl_console SYSTEM PRIVATE "${repo}/third_party/sdl3/include")
target_link_libraries(app_sdl_console PRIVATE host_app mikrobi_desktop mikrobi_board)

add_executable(mikrobi_sim main.cpp no_console.cpp console.hpp)
target_link_libraries(mikrobi_sim PRIVATE host_app host_platform)

if(MIKROBI_HOST_SDL)
    add_executable(mikrobi_sim_sdl main.cpp $<TARGET_OBJECTS:app_sdl_console>)
    target_link_libraries(mikrobi_sim_sdl PRIVATE host_app host_platform host_audio_sdl
        mikrobi_desktop_sdl)
endif()

if(BUILD_TESTING)
    add_subdirectory("${repo}/tests/FW-062" "${CMAKE_BINARY_DIR}/tests/FW-062")
endif()
