mikrobi_component(NAME ui_boot SOURCES boot.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-014" "${CMAKE_BINARY_DIR}/tests/FW-014")
endif()
