mikrobi_component(NAME link SOURCES link.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-055" "${CMAKE_BINARY_DIR}/tests/FW-055")
endif()
