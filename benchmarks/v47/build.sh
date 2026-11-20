#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
set -euxo pipefail
cd "$1"
mkdir bin
cmake -S source/profiling -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_C_FLAGS= \
  '-DCMAKE_C_FLAGS_RELEASE=-O3 -g -DNDEBUG' -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target ddc_profiling -j4
g++ -std=c++17 -O3 -g -DNDEBUG -Wall -Wextra -DBACKEND_NAME=\"c\" \
  -Isource/profiling/include harness/driver.cpp build/libddc_profiling.a \
  build/private-dependencies/libddc_private_dependencies.a -o bin/c
v47=libdatadog-x86_64-unknown-linux-gnu
g++ -std=c++17 -O3 -g -DNDEBUG -Wall -Wextra -DPA_BENCH_V47 -DBACKEND_NAME=\"v47\" \
  -I"$v47/include" harness/driver.cpp "$v47/lib/libdatadog_profiling.a" \
  -ldl -lrt -lpthread -lc -lm -lutil -o bin/v47
sha256sum bin/* build/libddc_profiling.a build/private-dependencies/libddc_private_dependencies.a \
  "$v47/lib/libdatadog_profiling.a" "$v47/include/datadog/"*.h > logs/binary-header-sha256.txt
for binary in bin/*; do file "$binary"; ldd "$binary"; done > logs/linkage.txt
