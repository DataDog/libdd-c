# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
cmake_minimum_required(VERSION 3.21)

set_property(
  DIRECTORY
  APPEND
  PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION"
)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" DDC_VERSION_RAW)
string(STRIP "${DDC_VERSION_RAW}" DDC_VERSION)
if(NOT DDC_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  message(FATAL_ERROR "Invalid VERSION '${DDC_VERSION}'; expected MAJOR.MINOR.PATCH")
endif()

project(libdd_c VERSION ${DDC_VERSION} LANGUAGES C)

include(cmake/Sanitizers.cmake)
add_subdirectory(vendor)

option(DDC_BUILD_PROFILING "Build the portable profiling core" OFF)
option(DDC_PROFILING_BUILD_TESTS "Build profiling correctness tests" OFF)
option(DDC_PROFILING_BUILD_EXAMPLES "Build C and C++ source consumers" OFF)
option(DDC_PROFILING_BUILD_CONSUMER_TESTS "Build independent Go pprof consumer tests" OFF)
if(DDC_BUILD_PROFILING OR DDC_PROFILING_BUILD_TESTS OR DDC_PROFILING_BUILD_EXAMPLES OR DDC_PROFILING_BUILD_CONSUMER_TESTS)
  if(DDC_PROFILING_BUILD_TESTS OR DDC_PROFILING_BUILD_CONSUMER_TESTS)
    enable_testing()
  endif()
  add_subdirectory(profiling)
endif()

option(DDC_BUILD_VENDOR_TESTS "Build private dependency smoke tests" OFF)
if(DDC_BUILD_VENDOR_TESTS)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/vendor/CMakeLists.txt")
    message(FATAL_ERROR
      "DDC_BUILD_VENDOR_TESTS requires tests/vendor, which is not included in source release archives.")
  endif()
  enable_testing()
  add_subdirectory(tests/vendor)
endif()
