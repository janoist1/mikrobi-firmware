set(contract "${repo}/tests/harness/contract")
file(GLOB vectors CONFIGURE_DEPENDS "${contract}/v1/vectors/*.json")
set(projection "${CMAKE_CURRENT_BINARY_DIR}/wire.txt")
add_custom_command(OUTPUT "${projection}"
    COMMAND "${repo}/.venv/bin/python" -I "${CMAKE_CURRENT_SOURCE_DIR}/vectors.py" "${projection}"
    DEPENDS vectors.py "${contract}/lock.json" ${vectors} VERBATIM)
add_executable(wire_test main.cpp contract_test.cpp vector_test.cpp schema_test.cpp "${projection}")
target_include_directories(wire_test SYSTEM PRIVATE "${repo}/third_party/doctest")
target_link_libraries(wire_test PRIVATE mikrobi::wire)
target_compile_definitions(wire_test PRIVATE WIRE_VECTORS="${projection}"
    WIRE_CONTROLS="${CMAKE_CURRENT_SOURCE_DIR}/controls.txt"
    WIRE_EXPORT="${CMAKE_CURRENT_BINARY_DIR}/bindings.json")
include("${repo}/third_party/doctest/doctest.cmake")
doctest_discover_tests(wire_test TEST_PREFIX "wire::" PROPERTIES TIMEOUT 20)
