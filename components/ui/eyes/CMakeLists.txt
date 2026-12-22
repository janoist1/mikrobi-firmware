mikrobi_component(NAME ui_eyes SOURCES eyes.cpp eyes_display.cpp scene.cpp text.cpp
    DEPENDS contract hal ui_boot)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-025" "${CMAKE_BINARY_DIR}/tests/FW-025")
endif()
