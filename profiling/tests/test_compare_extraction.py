#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Check benchmark configuration/path selection without invoking a build tool."""
import csv
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import compare_extraction as runner


class ComparisonRunnerTest(unittest.TestCase):
    def check_layout(self, configuration_directory, suffix):
        with tempfile.TemporaryDirectory(prefix="ddc runner ") as directory:
            root = Path(directory).resolve()
            build = root / "build"
            output = root / "results.csv"
            targets = [build / "build" / configuration_directory / f"bench_{side}{suffix}"
                       for side in ("before", "after")]
            calls = []
            compiler = "cl" if suffix else "clang"
            identity = "MSVC 19.44" if suffix else "Clang 20.1.8"

            def run(*args):
                calls.append(args)
                if args[0] == "git":
                    return runner.PIN if args[-1] == "HEAD" else ""
                if args[:2] == ("cmake", "-S"):
                    (build / "build").mkdir(parents=True)
                    (build / "build/compilers.txt").write_text(f"{identity}\n{identity}\n")
                    return "configured\n"
                if args[:2] == ("cmake", "--build"):
                    self.assertIn("--config", args)
                    self.assertEqual(args[args.index("--config") + 1], "Release")
                    (build / "build/benchmarks-Release.txt").write_text(
                        "\n".join(str(target) for target in targets) + "\n")
                    return "built\n"
                self.assertIn(args[0], [str(target) for target in targets])
                return f"mode,samples\n{args[1]},{args[2]}\n"

            arguments = ["compare_extraction.py", "--source", str(root / "source"),
                         "--build-dir", str(build), "--output", str(output),
                         "--samples", "25", "--repetitions", "1",
                         "--cc", compiler, "--cxx", compiler]
            with patch("sys.argv", arguments), patch.object(runner, "run", side_effect=run):
                runner.main()
            with output.open() as stream:
                self.assertEqual(len(list(csv.DictReader(stream))), 10)
            metadata = json.loads(output.with_suffix(".json").read_text())
            self.assertEqual(metadata["configuration"], "Release")
            self.assertEqual(metadata["compiler"], identity)
            self.assertEqual(metadata["cxx_compiler"], identity)
            for target in targets:
                self.assertEqual(sum(call[0] == str(target) for call in calls), 5)
            harness = (build / "harness/CMakeLists.txt").read_text()
            self.assertIn("$<TARGET_FILE:bench_before>", harness)
            self.assertIn("$<TARGET_FILE:bench_after>", harness)

    def test_single_configuration(self):
        self.check_layout("", "")

    def test_multi_configuration_with_executable_suffix(self):
        self.check_layout("Release", ".exe")


if __name__ == "__main__":
    unittest.main()
