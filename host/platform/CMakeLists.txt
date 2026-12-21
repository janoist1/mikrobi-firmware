# FW-061 host implementation of the HAL.

# Vendored Mbed TLS, reduced by mikrobi_mbedtls_config.h. It keeps the sanitizers but not our
# warning set. Leaving it out of the compile database keeps the analyzers on authored code. The
# source gate still requires every authored translation unit to appear there.
set(mbedtls "${repo}/third_party/mbedtls")
add_subdirectory(vendor_sources)
mikrobi_vendor_sources(mbedtls_sources "${mbedtls}")
add_library(mbedtls_subset STATIC ${mbedtls_sources})
set_target_properties(mbedtls_subset PROPERTIES EXPORT_COMPILE_COMMANDS OFF COMPILE_OPTIONS "-Wall")
if(MIKROBI_SANITIZER)
    target_compile_options(mbedtls_subset PRIVATE "-fsanitize=${MIKROBI_SANITIZER}"
        -fno-sanitize-recover=all -fno-omit-frame-pointer)
endif()
target_compile_definitions(mbedtls_subset PUBLIC
    MBEDTLS_CONFIG_FILE="mikrobi_mbedtls_config.h")
target_include_directories(mbedtls_subset PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(mbedtls_subset SYSTEM PUBLIC "${mbedtls}/include")

add_library(host_platform STATIC
    clocks.cpp
    file_storage.cpp
    flash_region.cpp
    robot_root.cpp
    tcp_socket.cpp
    tls_network.cpp
    tls_stream.cpp
    doubles/scripted_ble.cpp
    doubles/scripted_buttons.cpp
    doubles/scripted_camera.cpp
    doubles/scripted_power.cpp
    doubles/scripted_wake.cpp)
target_link_libraries(host_platform PUBLIC mikrobi::hal mikrobi::contract PRIVATE mbedtls_subset)
target_include_directories(host_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
