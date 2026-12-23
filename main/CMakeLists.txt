idf_component_register(SRCS bootstrap/app_main.cpp PRIV_REQUIRES esp_psram)

# The SDK relaxes these for its own code. Authored code gets them back as errors.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wshadow -Wconversion -Werror=trigraphs
    -Werror=extra -Werror=unused-parameter -Werror=sign-compare -Werror=enum-conversion
    -Werror=unused-function -Werror=unused-variable -Werror=unused-but-set-variable
    -Werror=deprecated-declarations)
