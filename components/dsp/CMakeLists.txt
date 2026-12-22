mikrobi_component(NAME dsp SOURCES front_end.cpp DEPENDS contract hal)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-012" "${CMAKE_BINARY_DIR}/tests/FW-012")
endif()
