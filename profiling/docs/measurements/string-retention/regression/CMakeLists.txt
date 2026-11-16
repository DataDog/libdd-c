cmake_minimum_required(VERSION 3.21)
project(string_retention_regression C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS OFF)
include("${SOURCE_ROOT}/profiling/vendor/symbols.cmake")
add_library(baseline STATIC ../baseline_profile_aggregation.c
  "${SOURCE_ROOT}/profiling/vendor/pb_common.c"
  "${SOURCE_ROOT}/profiling/vendor/pb_encode.c"
  "${SOURCE_ROOT}/profiling/vendor/zstd.c")
target_include_directories(baseline PRIVATE "${SOURCE_ROOT}/profiling/include" "${SOURCE_ROOT}/profiling/vendor")
target_compile_definitions(baseline PRIVATE ${DDC_PROFILE_VENDOR_SYMBOLS})
add_library(candidate STATIC IMPORTED)
set_target_properties(candidate PROPERTIES IMPORTED_LOCATION "${CANDIDATE_ARCHIVE}")
foreach(variant baseline candidate)
  add_executable(probe_${variant} ../retention_probe.c)
  target_include_directories(probe_${variant} PRIVATE "${SOURCE_ROOT}/profiling/include")
  target_link_libraries(probe_${variant} PRIVATE ${variant})
endforeach()
