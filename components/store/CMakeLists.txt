mikrobi_component(NAME store SOURCES record.cpp record_storage.cpp store.cpp DEPENDS contract hal)

if(BUILD_TESTING AND PROJECT_NAME STREQUAL "mikrobi_host")
    get_filename_component(store_repository_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    add_subdirectory("${store_repository_root}/tests/FW-008" "${CMAKE_BINARY_DIR}/tests/FW-008")
endif()
