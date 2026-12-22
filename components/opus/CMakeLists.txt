mikrobi_component(NAME opus SOURCES codec.cpp DEPENDS contract hal)

# Same scalar C11 codec on both targets. Compile exactly the release subset pinned by FW-019.
get_filename_component(opus_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(upstream "${opus_repo}/third_party/opus")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/SHA256SUMS")
file(STRINGS "${upstream}/SHA256SUMS" sources REGEX "\\.c$")
list(TRANSFORM sources REPLACE "^[0-9a-f]+  " "${upstream}/")
file(GLOB_RECURSE present CONFIGURE_DEPENDS "${upstream}/*.c")
list(SORT sources)
if(NOT sources OR NOT "${sources}" STREQUAL "${present}")
    message(FATAL_ERROR "Opus C sources differ from SHA256SUMS")
endif()

add_library(opus_subset STATIC ${sources})
set_target_properties(opus_subset PROPERTIES EXPORT_COMPILE_COMMANDS OFF COMPILE_OPTIONS "-Wall")
target_compile_options(opus_subset PRIVATE "$<$<CONFIG:Debug>:-O1>")
if(MIKROBI_SANITIZER)
    target_compile_options(opus_subset PRIVATE "-fsanitize=${MIKROBI_SANITIZER}"
        -fno-sanitize-recover=all -fno-omit-frame-pointer)
endif()
target_compile_definitions(opus_subset PRIVATE OPUS_BUILD FIXED_POINT DISABLE_FLOAT_API
    VAR_ARRAYS ENABLE_HARDENING CUSTOM_SUPPORT)
target_include_directories(opus_subset PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${upstream}"
    "${upstream}/celt" "${upstream}/silk" "${upstream}/silk/fixed")
target_include_directories(opus_subset SYSTEM PUBLIC "${upstream}/include")
target_link_libraries(opus PRIVATE opus_subset)

if(BUILD_TESTING AND NOT ESP_PLATFORM)
    add_subdirectory("../../tests/FW-019" "${CMAKE_BINARY_DIR}/tests/FW-019")
endif()
