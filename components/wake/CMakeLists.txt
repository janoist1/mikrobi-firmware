mikrobi_component(NAME wake SOURCES detector.cpp queue.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-013" "${CMAKE_BINARY_DIR}/tests/FW-013")
endif()
