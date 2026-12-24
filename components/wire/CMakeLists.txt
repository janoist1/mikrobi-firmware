mikrobi_component(NAME wire SOURCES codec.cpp json.cpp manifest.cpp media.cpp schema.cpp DEPENDS contract)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-018" "${CMAKE_BINARY_DIR}/tests/FW-018")
endif()
