mikrobi_component(NAME audio_history SOURCES history.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-021" "${CMAKE_BINARY_DIR}/tests/FW-021")
endif()
