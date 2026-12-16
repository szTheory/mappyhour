# SPDX-License-Identifier: Apache-2.0
# Opt-in probe of a libfuturo build; driven by run.sh, not by tools/check.sh.
cmake_minimum_required(VERSION 3.25)
project(mappyhour_native_probe LANGUAGES C)

set(MAPPY_PROBE_SOURCE "" CACHE PATH "libfuturo source tree (source consumer)")
set(MAPPY_PROBE_PREFIX "" CACHE PATH "libfuturo install prefix (installed consumer)")

if(MAPPY_PROBE_SOURCE)
  set(BUILD_TESTING OFF)
  add_subdirectory("${MAPPY_PROBE_SOURCE}" libfuturo EXCLUDE_FROM_ALL)
elseif(MAPPY_PROBE_PREFIX)
  find_package(libfuturo CONFIG REQUIRED NO_DEFAULT_PATH
    PATHS "${MAPPY_PROBE_PREFIX}")
else()
  message(FATAL_ERROR "Set MAPPY_PROBE_SOURCE or MAPPY_PROBE_PREFIX")
endif()

add_executable(mappy-native-probe probe.c)
set_target_properties(mappy-native-probe PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(mappy-native-probe PRIVATE
  -Wall -Wextra -Wpedantic -Wconversion -Werror)
target_link_libraries(mappy-native-probe PRIVATE libfuturo::libfuturo)
