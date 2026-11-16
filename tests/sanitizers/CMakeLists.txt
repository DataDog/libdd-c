# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
cmake_minimum_required(VERSION 3.21)
project(ddc_sanitizer_controls LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(../../cmake/Sanitizers.cmake)
if(NOT DDC_SANITIZERS)
  message(FATAL_ERROR "Select DDC_SANITIZERS explicitly for runtime controls")
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
foreach(control IN ITEMS clean clean_cpp heap overflow leak)
  if(control STREQUAL "clean_cpp")
    add_executable(control_${control} clean.cpp)
  else()
    add_executable(control_${control} ${control}.c)
  endif()
  ddc_instrument(control_${control})
endforeach()
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/executables-$<CONFIG>.txt"
  CONTENT "$<TARGET_FILE:control_clean>\n$<TARGET_FILE:control_clean_cpp>\n$<TARGET_FILE:control_heap>\n$<TARGET_FILE:control_overflow>\n$<TARGET_FILE:control_leak>\n")
get_filename_component(compiler_directory "${CMAKE_C_COMPILER}" DIRECTORY)
find_program(ddc_symbolizer NAMES llvm-symbolizer HINTS "${compiler_directory}")
execute_process(COMMAND "${CMAKE_C_COMPILER}" --print-resource-dir
  OUTPUT_VARIABLE runtime_directory OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(APPLE)
  execute_process(COMMAND xcrun --show-sdk-version
    OUTPUT_VARIABLE sdk_version OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
endif()
file(WRITE "${CMAKE_BINARY_DIR}/identity.txt"
  "system=${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}\nC=${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION} ${CMAKE_C_COMPILER}\nCXX=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} ${CMAKE_CXX_COMPILER}\nSDK=${sdk_version} ${CMAKE_OSX_SYSROOT} ${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}\nruntime=${runtime_directory}\nsanitizers=${DDC_SANITIZERS}\n")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
enable_testing()
add_test(NAME sanitizer_runtime COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check.py"
  --executables "${CMAKE_BINARY_DIR}/executables-$<CONFIG>.txt"
  --sanitizers "${DDC_SANITIZERS}" --output "${CMAKE_BINARY_DIR}/results.json")
set_tests_properties(sanitizer_runtime PROPERTIES TIMEOUT 300)
if(ddc_symbolizer)
  set_tests_properties(sanitizer_runtime PROPERTIES ENVIRONMENT "ASAN_SYMBOLIZER_PATH=${ddc_symbolizer}")
endif()
