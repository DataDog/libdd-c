# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
include(symbols.cmake)
add_library(ddc_private_dependencies STATIC pb_common.c pb_encode.c zstd.c)
target_include_directories(ddc_private_dependencies PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(ddc_private_dependencies PRIVATE ${DDC_PROFILE_VENDOR_SYMBOLS})
target_compile_features(ddc_private_dependencies PRIVATE c_std_11)
set_target_properties(ddc_private_dependencies PROPERTIES
  C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON C_EXTENSIONS OFF)
ddc_instrument(ddc_private_dependencies)
