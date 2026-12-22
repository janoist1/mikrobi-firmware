mikrobi_component(NAME wss SOURCES client.cpp upgrade.cpp frames.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-017" "${CMAKE_BINARY_DIR}/tests/FW-017")
endif()
