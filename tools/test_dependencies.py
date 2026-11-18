# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Regression checks for integrity failures, without network or compiler dependencies."""

import contextlib
import io
import json
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import dependencies


class IntegrityTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        shutil.copytree(dependencies.ROOT / "vendor", self.root / "vendor")
        shutil.copy(dependencies.ROOT / "LICENSE-3rdparty.csv", self.root)
        self.manifest = json.loads(dependencies.MANIFEST.read_text())
        root_patch = patch.object(dependencies, "ROOT", self.root)
        root_patch.start()
        self.addCleanup(root_patch.stop)

    def check(self):
        with contextlib.redirect_stdout(io.StringIO()):
            dependencies.check(self.manifest)

    def test_check_never_fetches(self):
        with patch("urllib.request.urlopen", side_effect=AssertionError("Network access")):
            self.check()

    def test_rejects_modified_import(self):
        with (self.root / "vendor/zstd.c").open("ab") as source:
            source.write(b"\n")
        with self.assertRaisesRegex(ValueError, "Checksum mismatch: vendor/zstd.c"):
            self.check()

    def test_rejects_unlisted_import(self):
        (self.root / "vendor/unlisted.h").write_bytes(b"")
        with self.assertRaisesRegex(ValueError, "Vendor inventory mismatch"):
            self.check()

    def test_rejects_inconsistent_inventory(self):
        with (self.root / "LICENSE-3rdparty.csv").open("a") as inventory:
            inventory.write("Unexpected,https://example.com,MIT,Someone\n")
        with self.assertRaisesRegex(ValueError, "differs from component inventory"):
            self.check()

    def test_rejects_corrupt_cached_source(self):
        name = next(iter(self.manifest["inputs"]))
        (self.root / name).write_bytes(b"corrupt")
        with self.assertRaisesRegex(ValueError, "Source checksum mismatch"):
            dependencies.source_bytes(self.manifest, self.root, name)


if __name__ == "__main__":
    unittest.main()
