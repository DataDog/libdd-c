# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
cmake_minimum_required(VERSION 3.21)
project(libdd_c LANGUAGES C)

option(DDC_PROFILING_BUILD_TESTS "Build profiling correctness tests" OFF)
option(DDC_PROFILING_BUILD_EXAMPLES "Build C and C++ source consumers" OFF)
if(DDC_PROFILING_BUILD_TESTS)
  enable_testing()
endif()
add_subdirectory(profiling)
