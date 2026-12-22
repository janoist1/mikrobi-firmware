mikrobi_component(NAME session SOURCES turn.cpp peer.cpp DEPENDS contract wire)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-020" "${CMAKE_BINARY_DIR}/tests/FW-020")
endif()
