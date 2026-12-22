mikrobi_component(NAME audio_playout SOURCES playout.cpp DEPENDS contract hal opus wire)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-022" "${CMAKE_BINARY_DIR}/tests/FW-022")
endif()
