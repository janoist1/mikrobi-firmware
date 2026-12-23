mikrobi_component(NAME diagnostics SOURCES command.cpp journal.cpp recorder.cpp report.cpp
                  DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-007" "${CMAKE_BINARY_DIR}/tests/FW-007")
endif()
