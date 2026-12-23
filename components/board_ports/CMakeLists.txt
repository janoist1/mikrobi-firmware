mikrobi_component(NAME board_ports SOURCES board_audio.cpp button_port.cpp panel_display.cpp robot.cpp
    DEPENDS app audio_driver audio_stream board contract diagnostics hal ui_boot)

if(MIKROBI_SANITIZER)
    # UBSan checks the dynamic type of the ports in test code, which has RTTI.
    target_compile_options(board_ports PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)
endif()

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-067" "${CMAKE_BINARY_DIR}/tests/FW-067")
endif()
