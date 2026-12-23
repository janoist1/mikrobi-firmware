mikrobi_component(NAME startup SOURCES health.cpp startup.cpp
    DEPENDS board board_ports contract diagnostics hal ui_boot)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-015" "${CMAKE_BINARY_DIR}/tests/FW-015")
endif()
