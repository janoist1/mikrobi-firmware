mikrobi_component(NAME update_health SOURCES boot.cpp hand_back.cpp journal.cpp trial.cpp
    DEPENDS board contract hal store)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../../tests/FW-009" "${CMAKE_BINARY_DIR}/tests/FW-009")
endif()
