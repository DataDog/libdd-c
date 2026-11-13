# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
cmake_minimum_required(VERSION 3.21)
project(libdd_c LANGUAGES C)

option(DDC_PROFILING_BUILD_TESTS "Build profiling correctness tests" OFF)
option(DDC_PROFILING_BUILD_BENCHMARKS "Build profiling cost measurements" OFF)
option(DDC_PROFILING_BUILD_EXAMPLES "Build C and C++ source consumers" OFF)
if(DDC_PROFILING_BUILD_TESTS)
  enable_testing()
  find_package(Python3 QUIET COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME ddc_profiling_comparison_runner COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/profiling/tests/test_compare_extraction.py")
    add_test(NAME ddc_profiling_symbol_parser COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/profiling/tests/test_check_symbols.py")
  endif()
endif()
add_subdirectory(profiling)
