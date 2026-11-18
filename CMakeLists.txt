# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
cmake_minimum_required(VERSION 3.21)
project(libdd_c LANGUAGES C)

include(cmake/Sanitizers.cmake)
add_subdirectory(vendor)

option(DDC_BUILD_VENDOR_TESTS "Build private dependency smoke tests" OFF)
if(DDC_BUILD_VENDOR_TESTS)
  enable_testing()
  add_subdirectory(tests/vendor)
endif()
