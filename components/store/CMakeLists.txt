mikrobi_component(NAME store SOURCES record.cpp store.cpp DEPENDS contract hal)

if(BUILD_TESTING AND PROJECT_NAME STREQUAL "mikrobi_host")
    add_subdirectory("${repo}/tests/FW-008" "${CMAKE_BINARY_DIR}/tests/FW-008")
endif()
