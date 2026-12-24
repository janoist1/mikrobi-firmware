mikrobi_component(NAME ui_eyes SOURCES classic_effects.cpp classic_eyes.cpp eyes.cpp eyes_display.cpp
    modern_eyes.cpp scene.cpp smooth.cpp text.cpp
    DEPENDS contract hal ui_boot)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-025" "${CMAKE_BINARY_DIR}/tests/FW-025")
endif()
