# The T25S application, built by tools/build/t25s.py in an ESP-IDF v6.0.2 environment.
cmake_minimum_required(VERSION 3.24)

# There are no managed components, so nothing is fetched during a build.
set(ENV{IDF_COMPONENT_MANAGER} 0)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# The portable leaves are no SDK components. tools/build adds them as plain libraries.
file(GLOB leaves "${CMAKE_CURRENT_LIST_DIR}/components/*")
idf_build_set_property(EXTRA_COMPONENT_EXCLUDE_DIRS "${leaves}")
idf_build_set_property(MINIMAL_BUILD ON)

# A fixed version, so the image depends on the sources only. The manifest names the commit.
set(PROJECT_VER 0.0.0)
project(mikrobi_firmware)
add_subdirectory(tools/build)
