mikrobi_component(NAME tools_registry SOURCES registry.cpp DEPENDS tools_tuning wire)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-027" "${CMAKE_BINARY_DIR}/tests/FW-027")
endif()
