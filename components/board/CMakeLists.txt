mikrobi_component(NAME board SOURCES bring_up.cpp button.cpp i2c_bus.cpp panel.cpp
    DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-005" "${CMAKE_BINARY_DIR}/tests/FW-005")
endif()
