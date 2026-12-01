# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
include("${PROJECT_SOURCE_DIR}/vendor/symbols.cmake")
add_executable(ddc_vendor_smoke smoke.c)
target_include_directories(ddc_vendor_smoke PRIVATE "${PROJECT_SOURCE_DIR}/vendor")
target_compile_definitions(ddc_vendor_smoke PRIVATE ${DDC_PROFILE_VENDOR_SYMBOLS})
target_compile_features(ddc_vendor_smoke PRIVATE c_std_11)
set_target_properties(ddc_vendor_smoke PROPERTIES C_EXTENSIONS OFF)
target_link_libraries(ddc_vendor_smoke PRIVATE ddc_private_dependencies ddc_private_nanopb)
ddc_instrument(ddc_vendor_smoke)
add_test(NAME vendor-smoke COMMAND ddc_vendor_smoke)

find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
add_test(NAME vendor-integrity COMMAND "${Python3_EXECUTABLE}"
  "${PROJECT_SOURCE_DIR}/tools/dependencies.py" check)
add_test(NAME vendor-tool-tests COMMAND "${Python3_EXECUTABLE}" -m unittest discover
  -s "${PROJECT_SOURCE_DIR}/tools" -p "test_*.py")
set_tests_properties(vendor-smoke vendor-integrity vendor-tool-tests PROPERTIES TIMEOUT 30)
