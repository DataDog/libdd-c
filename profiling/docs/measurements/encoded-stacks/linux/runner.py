# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time

root = Path(sys.argv[1]).resolve()
commit = sys.argv[2]
source = root / "source"
evidence = root / "evidence"
evidence.mkdir(exist_ok=True)

def run(args, log, env=None):
    started = time.monotonic()
    with (evidence / log).open("w") as output:
        result = subprocess.run(args, cwd=source, env=env, stdout=output, stderr=subprocess.STDOUT)
    return {"command": args, "exit_code": result.returncode, "duration_seconds": round(time.monotonic() - started, 3), "log": log}

env = dict(os.environ)
env.update(ASAN_OPTIONS="detect_leaks=1:halt_on_error=1:strict_string_checks=1:detect_stack_use_after_return=1", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
summary = {
    "source_commit": commit,
    "source_root": str(source),
    "system": {"os": platform.system(), "kernel": platform.release(), "architecture": platform.machine(), "libc": platform.libc_ver()},
    "compilers": {compiler: subprocess.check_output([compiler, "--version"], text=True).strip() for compiler in ["clang", "gcc"]},
    "cmake": subprocess.check_output(["cmake", "--version"], text=True).splitlines()[0],
    "sanitizer_environment": {key: env[key] for key in ["ASAN_OPTIONS", "UBSAN_OPTIONS"]},
    "decoder": {"version": "1.5.7", "offline": True, "source": str(root / "decoder"), "archive_sha256": "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3"},
    "source_sha256": {f: hashlib.sha256((source / f).read_bytes()).hexdigest() for f in ["profiling/src/profile_aggregation.c", "profiling/include/ddc/profiling.h", "profiling/CMakeLists.txt", "profiling/tests/test.c", "profiling/tests/stack_encoding.c", "profiling/tests/bench.cpp"]},
    "configurations": {},
}
failed = False
for name, sanitizers, build_type, cc, cxx in [("gcc-asan-ubsan", "address,undefined", "Debug", "gcc", "g++"), ("ubsan", "undefined", "RelWithDebInfo", "clang", "clang++")]:
    print("Starting " + name, flush=True)
    build = root / ("build-" + name)
    flags = "-fsanitize=" + sanitizers + " -fno-sanitize-recover=all -fno-omit-frame-pointer"
    if "address" in sanitizers:
        flags += " -fsanitize-address-use-after-scope"
    steps = []
    entry = {"build_type": build_type, "cc": cc, "cxx": cxx, "steps": steps}
    summary["configurations"][name] = entry
    args = ["cmake", "-S", str(source), "-B", str(build), "-G", "Unix Makefiles", "-DCMAKE_C_COMPILER=/usr/bin/" + cc, "-DCMAKE_CXX_COMPILER=/usr/bin/" + cxx, "-DCMAKE_C_STANDARD=11", "-DCMAKE_C_EXTENSIONS=OFF", "-DCMAKE_CXX_STANDARD=11", "-DCMAKE_CXX_EXTENSIONS=OFF", "-DCMAKE_BUILD_TYPE=" + build_type, "-DCMAKE_C_FLAGS=" + flags, "-DCMAKE_CXX_FLAGS=" + flags, "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=" + sanitizers, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DDDC_PROFILING_BUILD_TESTS=ON", "-DDDC_PROFILING_BUILD_EXAMPLES=ON", "-DDDC_PROFILING_BUILD_BENCHMARKS=ON", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON", "-DFETCHCONTENT_SOURCE_DIR_DDC_TEST_ZSTD=" + str(root / "decoder")]
    for label, command in [("configure", args), ("build", ["cmake", "--build", str(build), "--parallel", "4"]), ("ctest", ["ctest", "--test-dir", str(build), "--output-on-failure", "--timeout", "180"])]:
        step = run(command, name + "-" + label + ".log", env)
        steps.append(step)
        print(name + " " + label + ": " + str(step["exit_code"]), flush=True)
        if step["exit_code"] != 0:
            break
    if all(step["exit_code"] == 0 for step in steps) and len(steps) == 3:
        listing = subprocess.check_output(["ctest", "--test-dir", str(build), "--show-only=json-v1"], cwd=source, env=env, text=True)
        entry["tests"] = [test["name"] for test in json.loads(listing)["tests"]]
        if len(entry["tests"]) != 7:
            raise RuntimeError("Expected seven sanitizer CTests; symbol inventory is intentionally skipped")
        steps.append(run([str(build / "profiling/ddc_profiling_test_normal"), str(evidence / (name + "-semantic.pprof.zst"))], name + "-semantic.log", env))
        for mode in ["repeated", "unique", "deep", "labels", "recovery"]:
            steps.append(run([str(build / "profiling/ddc_profiling_bench"), mode, "1000"], name + "-smoke-" + mode + ".csv", env))
        entry["semantic_sha256"] = hashlib.sha256((evidence / (name + "-semantic.pprof.zst")).read_bytes()).hexdigest()
    entry["status"] = "passed" if all(step["exit_code"] == 0 for step in steps) and len(steps) == 9 else "failed"
    failed = failed or entry["status"] != "passed"
    (evidence / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(name + ": " + entry["status"], flush=True)
sys.exit(1 if failed else 0)
