# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
include(symbols.cmake)
add_library(ddc_private_dependencies STATIC zstd.c)
target_include_directories(ddc_private_dependencies PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(ddc_private_dependencies PRIVATE ${DDC_PROFILE_VENDOR_SYMBOLS})
target_compile_features(ddc_private_dependencies PRIVATE c_std_11)
set_target_properties(ddc_private_dependencies PROPERTIES
  C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON C_EXTENSIONS OFF)
ddc_instrument(ddc_private_dependencies)

# Test-only reference encoder for differential protobuf wire tests and vendor smoke checks.
add_library(ddc_private_nanopb STATIC EXCLUDE_FROM_ALL pb_common.c pb_encode.c)
target_include_directories(ddc_private_nanopb PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(ddc_private_nanopb PRIVATE ${DDC_PROFILE_VENDOR_SYMBOLS})
target_compile_features(ddc_private_nanopb PRIVATE c_std_11)
set_target_properties(ddc_private_nanopb PROPERTIES
  C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON C_EXTENSIONS OFF)
ddc_instrument(ddc_private_nanopb)
