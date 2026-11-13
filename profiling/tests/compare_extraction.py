#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Build and run one C++ workload against both C engines, without editing the source."""
import argparse
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import subprocess

PIN = "86dd462ebad979855ac7119017a813fe9748f9ad"


def run(*args):
    return subprocess.check_output(args, text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="pinned dd-win-prof checkout")
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="raw CSV, with JSON metadata alongside")
    parser.add_argument("--samples", type=int, default=100000)
    parser.add_argument("--repetitions", type=int, default=7)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--cmake-arg", action="append", default=[],
                        help="additional CMake argument, e.g. --cmake-arg=-DCMAKE_AR=/usr/bin/ar")
    args = parser.parse_args()
    source = args.source.resolve()
    if run("git", "-C", str(source), "rev-parse", "HEAD").strip() != PIN:
        parser.error("source HEAD does not match the extraction pin")
    if run("git", "-C", str(source), "status", "--porcelain").strip():
        parser.error("source checkout is not clean")
    if args.samples <= 0 or args.repetitions <= 0:
        parser.error("samples and repetitions must be positive")
    feature = Path(__file__).resolve().parents[1]
    build = args.build_dir.resolve()
    harness = build / "harness"
    harness.mkdir(parents=True, exist_ok=True)
    (harness / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.21)
project(extraction_comparison LANGUAGES C CXX)
set(CMAKE_C_EXTENSIONS OFF)
set(PA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PA_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
set(DDC_PROFILING_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(DDC_PROFILING_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(DDC_PROFILING_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("{(source / 'packages/profile-aggregation').as_posix()}" before)
add_subdirectory("{feature.as_posix()}" after)
foreach(side IN ITEMS before after)
  add_executable(bench_${{side}} "{(feature / 'tests/bench.cpp').as_posix()}")
  target_compile_features(bench_${{side}} PRIVATE cxx_std_11)
  if(side STREQUAL "before")
    target_compile_definitions(bench_${{side}} PRIVATE DDC_BENCH_BASELINE)
    target_link_libraries(bench_${{side}} PRIVATE profile_aggregation)
  else()
    target_link_libraries(bench_${{side}} PRIVATE ddc_profiling)
  endif()
  if(WIN32)
    target_link_libraries(bench_${{side}} PRIVATE psapi)
  endif()
endforeach()
file(GENERATE OUTPUT "${{CMAKE_BINARY_DIR}}/benchmarks-$<CONFIG>.txt"
  CONTENT "$<TARGET_FILE:bench_before>\\n$<TARGET_FILE:bench_after>\\n")
file(WRITE "${{CMAKE_BINARY_DIR}}/compilers.txt"
  "${{CMAKE_C_COMPILER_ID}} ${{CMAKE_C_COMPILER_VERSION}}\\n"
  "${{CMAKE_CXX_COMPILER_ID}} ${{CMAKE_CXX_COMPILER_VERSION}}\\n")
''')
    configure = ["cmake", "-S", str(harness), "-B", str(build / "build"),
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                 f"-DCMAKE_C_COMPILER={args.cc}", f"-DCMAKE_CXX_COMPILER={args.cxx}", *args.cmake_arg]
    build_command = ["cmake", "--build", str(build / "build"), "--config", "Release", "-j4"]
    log = run(*configure) + run(*build_command)
    (build / "build.log").write_text(log)
    before, after = (build / "build/benchmarks-Release.txt").read_text().splitlines()
    compiler, cxx_compiler = (build / "build/compilers.txt").read_text().splitlines()
    executables = {"before": before, "after": after}
    rows = []
    for repetition in range(args.repetitions):
        for mode in ("repeated", "unique", "deep", "labels", "recovery"):
            sides = ("before", "after") if repetition % 2 == 0 else ("after", "before")
            for side in sides:
                output = run(executables[side], mode, str(args.samples))
                row = next(csv.DictReader(io.StringIO(output)))
                rows.append({"side": side, "repetition": repetition, **row})
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    metadata = {"source_commit": PIN, "platform": platform.platform(),
                "machine": platform.machine(), "python": platform.python_version(),
                "compiler": compiler, "cxx_compiler": cxx_compiler, "configure": configure,
                "build": build_command, "configuration": "Release",
                "samples": args.samples, "repetitions": args.repetitions,
                "allocator": "malloc/free, requested sizes tracked by engine callbacks",
                "process_isolation": "fresh process for each side/mode/repetition",
                "ordering": "before/after alternated by repetition",
                "environment_flags": {k: os.environ.get(k) for k in ("CFLAGS", "CXXFLAGS", "LDFLAGS")},
                "destination_inputs_sha256": {
                    str(path.relative_to(feature)): hashlib.sha256(path.read_bytes()).hexdigest()
                    for path in sorted(feature.rglob("*"))
                    if path.is_file() and (path.suffix in (".c", ".h", ".cpp", ".cmake")
                                           or path.name == "CMakeLists.txt")}}
    args.output.with_suffix(".json").write_text(json.dumps(metadata, indent=2) + "\n")
    print(f"Wrote {len(rows)} measurements to {args.output}")


if __name__ == "__main__":
    main()
