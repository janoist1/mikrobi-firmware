# TFLite Micro with the esp-nn kernels of the S3 and the micro speech front end, for main/wake. Each
# library is exactly the reviewed subset of its SHA256SUMS. The host links none of them: the ledger
# clears them for the target only.
idf_build_get_property(config_dir CONFIG_DIR)

function(wake_library name upstream)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/SHA256SUMS")
    file(STRINGS "${upstream}/SHA256SUMS" sources REGEX "\\.(c|cc|S)$")
    list(TRANSFORM sources REPLACE "^[0-9a-f]+  " "${upstream}/")
    file(GLOB_RECURSE present CONFIGURE_DEPENDS "${upstream}/*.c" "${upstream}/*.cc" "${upstream}/*.S")
    list(SORT sources)
    if(NOT sources OR NOT "${sources}" STREQUAL "${present}")
        message(FATAL_ERROR "${name}: sources differ from SHA256SUMS")
    endif()
    add_library(${name} STATIC ${sources})
    # Speed and dialect as upstream. -w because nobody here changes this code.
    set_target_properties(${name} PROPERTIES EXPORT_COMPILE_COMMANDS OFF
        C_EXTENSIONS ON CXX_EXTENSIONS ON COMPILE_OPTIONS
        "-w;-O2;-mlongcalls;$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti>")
    target_compile_definitions(${name} PRIVATE ESP_PLATFORM)
    target_include_directories(${name} PRIVATE "${config_dir}")
    target_link_libraries(${name} PRIVATE idf::esp_common idf::heap)
endfunction()

wake_library(wake_nn "${repo}/third_party/esp-nn")
# The switch comes from the Kconfig of esp-nn, which is no SDK component here.
target_compile_definitions(wake_nn PUBLIC CONFIG_NN_OPTIMIZED=1)
target_include_directories(wake_nn PRIVATE "${repo}/third_party/esp-nn/src/common")
target_include_directories(wake_nn SYSTEM PUBLIC "${repo}/third_party/esp-nn/include")
target_link_libraries(wake_nn PRIVATE idf::esp_hw_support idf::freertos)

wake_library(wake_front_end "${repo}/third_party/micro-speech-features")
target_include_directories(wake_front_end SYSTEM PUBLIC
    "${repo}/third_party/micro-speech-features/include" "${repo}/third_party/micro-speech-features/src")

set(tflm "${repo}/third_party/esp-tflite-micro")
wake_library(wake_tflm "${tflm}")
# Of the headers too, so main/wake gets the same. A failure is reported as a status, not as text.
target_compile_definitions(wake_tflm PUBLIC TF_LITE_STATIC_MEMORY TF_LITE_DISABLE_X86_NEON
    TF_LITE_STRIP_ERROR_STRINGS FLATBUFFERS_LOCALE_INDEPENDENT=0 FLATBUFFERS_PREFER_PRINTF=1
    PRIVATE ESP_NN)
target_include_directories(wake_tflm SYSTEM PUBLIC "${tflm}" "${tflm}/third_party/flatbuffers/include")
target_link_libraries(wake_tflm PRIVATE wake_nn idf::esp_timer)
