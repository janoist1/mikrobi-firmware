mikrobi_component(NAME power SOURCES battery.cpp volume.cpp DEPENDS hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-024" "${CMAKE_BINARY_DIR}/tests/FW-024")
endif()
