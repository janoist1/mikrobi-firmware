mikrobi_component(NAME audio_driver SOURCES capture.cpp duplex.cpp es8388.cpp playback.cpp ring.cpp
    DEPENDS board contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-011" "${CMAKE_BINARY_DIR}/tests/FW-011")
endif()
