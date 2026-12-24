mikrobi_component(NAME cues_explicit SOURCES explicit.cpp player.cpp tone.cpp
    DEPENDS audio_playout contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-026" "${CMAKE_BINARY_DIR}/tests/FW-026")
endif()
