#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Require stable clean launches and fatal, diagnostic-bearing sanitizer faults."""
import argparse
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys


CLEAN_REPETITIONS = 20
RUN_TIMEOUT_SECONDS = 60
CLEANUP_TIMEOUT_SECONDS = 15
SANITIZER_OPTIONS = ("ASAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS")
CLEAN_FAILURE_PATTERN = r"AddressSanitizer|LeakSanitizer|runtime error:"


def parse_arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executables", type=Path, required=True)
    parser.add_argument(
        "--sanitizers",
        required=True,
        choices=["address", "undefined", "address,undefined"],
    )
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    executables = args.executables.read_text().splitlines()
    if len(executables) != 5:
        parser.error("Expected two clean controls and three negative controls")
    return args, executables


def sanitizer_environment(sanitizers):
    environment = os.environ.copy()
    for key in SANITIZER_OPTIONS:
        environment.pop(key, None)
    environment["ASAN_OPTIONS"] = (
        "halt_on_error=1:abort_on_error=1:strict_string_checks=1:"
        "detect_stack_use_after_return=1"
    )
    if sys.platform.startswith("linux"):
        environment["ASAN_OPTIONS"] += ":detect_leaks=1"
    environment["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    environment["LSAN_OPTIONS"] = "exitcode=23"
    if "undefined" in sanitizers and environment.get("ASAN_SYMBOLIZER_PATH"):
        environment["UBSAN_OPTIONS"] += (
            ':external_symbolizer_path="' + environment["ASAN_SYMBOLIZER_PATH"] + '"'
        )
    return environment


def create_report(args, environment):
    return {
        "status": "failed",
        "platform": platform.platform(),
        "libc": platform.libc_ver(),
        "sanitizers": args.sanitizers,
        "identity": args.output.with_name("identity.txt").read_text(),
        "options": {key: environment[key] for key in SANITIZER_OPTIONS},
        "runs": [],
    }


def save_report(report, output):
    output.write_text(json.dumps(report, indent=2) + "\n")


def control_cases(executables, sanitizers):
    clean_c, clean_cpp, heap, overflow, leak = executables
    for executable in (clean_c, clean_cpp):
        for _ in range(CLEAN_REPETITIONS):
            yield executable, None
    if "address" in sanitizers:
        yield heap, r"AddressSanitizer: heap-buffer-overflow"
        if sys.platform.startswith("linux"):
            yield leak, r"LeakSanitizer: detected memory leaks"
    if "undefined" in sanitizers:
        yield overflow, r"runtime error: signed integer overflow"


def sample_hung_process(process, entry, output):
    if sys.platform != "darwin":
        return
    try:
        subprocess.run(
            ["sample", str(process.pid), "2", "-file", str(output.with_suffix(".sample.txt"))],
            capture_output=True,
            timeout=CLEANUP_TIMEOUT_SECONDS,
            check=True,
        )
    except (OSError, subprocess.SubprocessError) as error:
        entry["sample_error"] = str(error)


def capture_output(process, entry, output):
    try:
        return process.communicate(timeout=RUN_TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        entry["timeout"] = True
        try:
            sample_hung_process(process, entry, output)
        finally:
            process.kill()
        return process.communicate(timeout=CLEANUP_TIMEOUT_SECONDS)
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=CLEANUP_TIMEOUT_SECONDS)


def execute_control(entry, environment, output):
    process = subprocess.Popen(
        [entry["executable"]],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=environment,
    )
    stdout, stderr = capture_output(process, entry, output)
    entry.update(
        exit=process.returncode,
        stdout=stdout.decode(errors="replace"),
        stderr=stderr.decode(errors="replace"),
    )


def validate_run(entry):
    executable = entry["executable"]
    if entry.get("timeout"):
        raise RuntimeError("Timed out: " + executable)
    diagnostic = entry["expected_diagnostic"]
    text = entry["stdout"] + entry["stderr"]
    if diagnostic:
        if entry["exit"] == 0 or not re.search(diagnostic, text):
            raise RuntimeError("Missing fatal sanitizer diagnostic: " + executable)
        return
    if entry["exit"] != 0 or re.search(CLEAN_FAILURE_PATTERN, text):
        raise RuntimeError("Clean control failed: " + executable)


def run_controls(cases, environment, report, output):
    for executable, diagnostic in cases:
        entry = {
            "executable": executable,
            "expected_diagnostic": diagnostic,
            "timeout_seconds": RUN_TIMEOUT_SECONDS,
        }
        report["runs"].append(entry)
        save_report(report, output)
        execute_control(entry, environment, output)
        save_report(report, output)
        validate_run(entry)


def main():
    args, executables = parse_arguments()
    environment = sanitizer_environment(args.sanitizers)
    report = create_report(args, environment)
    try:
        cases = control_cases(executables, args.sanitizers)
        run_controls(cases, environment, report, args.output)
        report["status"] = "passed"
    except Exception as error:
        report["error"] = str(error)
    finally:
        save_report(report, args.output)
    print(report["status"] + ": " + str(args.output))
    if report["status"] != "passed":
        print(report.get("error"), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
