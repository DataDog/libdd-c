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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executables", type=Path, required=True)
    parser.add_argument("--sanitizers", required=True,
                        choices=["address", "undefined", "address,undefined"])
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    executables = args.executables.read_text().splitlines()
    if len(executables) != 5:
        parser.error("Expected two clean controls and three negative controls")
    env = os.environ.copy()
    for key in ("ASAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS"):
        env.pop(key, None)
    env["ASAN_OPTIONS"] = "halt_on_error=1:abort_on_error=1:strict_string_checks=1:detect_stack_use_after_return=1"
    if sys.platform.startswith("linux"):
        env["ASAN_OPTIONS"] += ":detect_leaks=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    env["LSAN_OPTIONS"] = "exitcode=23"
    if env.get("ASAN_SYMBOLIZER_PATH"):
        env["UBSAN_OPTIONS"] += ":external_symbolizer_path=" + env["ASAN_SYMBOLIZER_PATH"]
    report = {"status": "failed", "platform": platform.platform(), "libc": platform.libc_ver(),
              "sanitizers": args.sanitizers, "identity": args.output.with_name("identity.txt").read_text(),
              "options": {k: env[k] for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS")},
              "runs": []}

    def save():
        args.output.write_text(json.dumps(report, indent=2) + "\n")

    def run(executable, diagnostic=None):
        entry = {"executable": executable, "expected_diagnostic": diagnostic, "timeout_seconds": 60}
        report["runs"].append(entry)
        save()
        proc = subprocess.Popen([executable], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        try:
            stdout, stderr = proc.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            entry["timeout"] = True
            try:
                if sys.platform == "darwin":
                    subprocess.run(["sample", str(proc.pid), "2", "-file",
                                    str(args.output.with_suffix(".sample.txt"))],
                                   capture_output=True, timeout=15, check=True)
            except (OSError, subprocess.SubprocessError) as error:
                entry["sample_error"] = str(error)
            finally:
                proc.kill()
            stdout, stderr = proc.communicate(timeout=15)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=15)
        entry.update(exit=proc.returncode, stdout=stdout.decode(errors="replace"),
                     stderr=stderr.decode(errors="replace"))
        save()
        text = entry["stdout"] + entry["stderr"]
        if entry.get("timeout"):
            raise RuntimeError("Timed out: " + executable)
        if diagnostic:
            if not entry["exit"] or not re.search(diagnostic, text):
                raise RuntimeError("Missing fatal sanitizer diagnostic: " + executable)
        elif entry["exit"] or re.search(r"AddressSanitizer|LeakSanitizer|runtime error:", text):
            raise RuntimeError("Clean control failed: " + executable)

    try:
        for executable in executables[:2]:
            for _ in range(20):
                run(executable)
        if "address" in args.sanitizers:
            run(executables[2], r"AddressSanitizer: heap-buffer-overflow")
            if sys.platform.startswith("linux"):
                run(executables[4], r"LeakSanitizer: detected memory leaks")
        if "undefined" in args.sanitizers:
            run(executables[3], r"runtime error: signed integer overflow")
        report["status"] = "passed"
    except Exception as error:
        report["error"] = str(error)
    finally:
        save()
    print(report["status"] + ": " + str(args.output))
    if report["status"] != "passed":
        print(report.get("error"), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
