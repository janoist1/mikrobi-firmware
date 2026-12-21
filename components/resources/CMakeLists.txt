mikrobi_component(NAME resources SOURCES lease_owner.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-006" "${CMAKE_BINARY_DIR}/tests/FW-006")
endif()
