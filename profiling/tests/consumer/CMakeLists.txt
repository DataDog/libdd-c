# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
find_program(DDC_CONSUMER_GO go REQUIRED)
execute_process(COMMAND "${CMAKE_COMMAND}" -E env GOTOOLCHAIN=local GO111MODULE=on GOWORK=off
  "${DDC_CONSUMER_GO}" env GOVERSION
  OUTPUT_VARIABLE ddc_go_version OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT ddc_go_version MATCHES "^go([0-9]+\\.[0-9]+)" OR CMAKE_MATCH_1 VERSION_LESS "1.26")
  message(FATAL_ERROR "Consumer tests require provisioned Go >= 1.26; found '${ddc_go_version}'. No toolchains are downloaded.")
endif()

add_executable(ddc_consumer_fixtures generator/fixtures.c)
target_compile_features(ddc_consumer_fixtures PRIVATE c_std_99)
target_link_libraries(ddc_consumer_fixtures PRIVATE ddc::profiling)
ddc_instrument(ddc_consumer_fixtures)

set(ddc_consumer_binary "${CMAKE_CURRENT_BINARY_DIR}/consumer-test${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(OUTPUT "${ddc_consumer_binary}"
  COMMAND "${CMAKE_COMMAND}" -E env GO111MODULE=on GOWORK=off GOFLAGS=
    GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
    "${DDC_CONSUMER_GO}" test -mod=readonly -c -o "${ddc_consumer_binary}" .
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS consumer_test.go go.mod go.sum
  COMMENT "Building consumer adapter offline (provision the Go module cache first)"
  VERBATIM)
add_custom_target(ddc_consumer_adapter ALL DEPENDS "${ddc_consumer_binary}")

set(ddc_consumer_fixtures "${CMAKE_CURRENT_BINARY_DIR}/fixtures")
file(MAKE_DIRECTORY "${ddc_consumer_fixtures}")
add_test(NAME ddc_consumer_generate COMMAND ddc_consumer_fixtures "${ddc_consumer_fixtures}")
set_tests_properties(ddc_consumer_generate PROPERTIES FIXTURES_SETUP ddc_consumer_data TIMEOUT 60)
add_test(NAME ddc_consumer_compatibility COMMAND "${ddc_consumer_binary}"
  -test.v -test.run=TestConsumer$ -fixtures "${ddc_consumer_fixtures}")
add_test(NAME ddc_consumer_rewrite_diagnostic COMMAND "${ddc_consumer_binary}"
  -test.v -test.run=TestRewriteDiagnostic$ -fixtures "${ddc_consumer_fixtures}")
set_tests_properties(ddc_consumer_compatibility ddc_consumer_rewrite_diagnostic
  PROPERTIES FIXTURES_REQUIRED ddc_consumer_data TIMEOUT 60)
