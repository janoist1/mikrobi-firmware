mikrobi_component(NAME board_ports SOURCES board_audio.cpp button_port.cpp panel_display.cpp robot.cpp
    settings_part.cpp
    DEPENDS app_core audio_driver audio_stream board contract cues_explicit diagnostics hal
    power store tools_registry tools_tuning ui_boot wake)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-067" "${CMAKE_BINARY_DIR}/tests/FW-067")
endif()
