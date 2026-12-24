mikrobi_component(NAME update_download SOURCES http_get.cpp image.cpp updater.cpp
    DEPENDS contract hal store update_health wire)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-038" "${CMAKE_BINARY_DIR}/tests/FW-038")
endif()
