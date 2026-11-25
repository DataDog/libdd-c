# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
cmake_minimum_required(VERSION 3.21)
project(libdd_c LANGUAGES C)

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
  enable_testing()
  add_subdirectory(tests/vendor)
endif()
