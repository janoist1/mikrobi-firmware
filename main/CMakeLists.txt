# The host's TLS port serves both. It uses the BSD sockets and the Mbed TLS of the SDK here.
idf_component_register(
    SRCS bootstrap/app_main.cpp board/adc_supply.cpp board/esp_driver.cpp board/jd9853_tuning.cpp
        audio/esp_i2s.cpp startup/esp_machine.cpp t25s/robot.cpp
        wake/models.cpp wake/tflm_engine.cpp
        net/home_network.cpp net/nvs_records.cpp net/nvs_text.cpp net/wifi_driver.cpp
        diagnostics/native_diagnostics.cpp
        ../host/platform/tcp_socket.cpp ../host/platform/tls_network.cpp
        ../host/platform/tls_stream.cpp
    PRIV_INCLUDE_DIRS . diagnostics net t25s ../host/platform
    PRIV_REQUIRES esp_adc esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_ledc
        esp_app_format esp_driver_spi esp_driver_usb_serial_jtag esp_event esp_lcd esp_netif esp_partition esp_psram esp_timer
        esp_wifi lwip mbedtls nvs_flash)

# tools/build/t25s.py generates mikrobi/net/built_server.hpp there, from a private file or empty.
if(NOT EXISTS "${MIKROBI_SERVER_INCLUDE}/mikrobi/net/built_server.hpp")
    message(FATAL_ERROR "No server constants. Build with tools/build/t25s.py")
endif()
target_include_directories(${COMPONENT_LIB} PRIVATE "${MIKROBI_SERVER_INCLUDE}")

# The SDK relaxes these for its own code. Authored code gets them back as errors.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wshadow -Wconversion -Werror=trigraphs
    -Werror=extra -Werror=unused-parameter -Werror=sign-compare -Werror=enum-conversion
    -Werror=unused-function -Werror=unused-variable -Werror=unused-but-set-variable
    -Werror=deprecated-declarations)
