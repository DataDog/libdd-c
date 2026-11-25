# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

import hashlib
import io
import json
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools import package_source

COMMIT = "a" * 40
SOURCE = b"/* Copyright 2026 Example. */\nint value = 3; /* ordinary words */\n"


def snapshot():
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode="w") as archive:
        for name, contents, mode in [
            ("vendor/test.c", SOURCE, 0o644),
            ("LICENSE", b"License text\n", 0o644),
            ("run.sh", b"#!/bin/sh\nexit 0\n", 0o755),
        ]:
            member = tarfile.TarInfo(name)
            member.size, member.mode, member.mtime = len(contents), mode, 12345
            archive.addfile(member, io.BytesIO(contents))
    return data.getvalue()


class PackageTests(unittest.TestCase):
    def test_deterministic_archive_with_hashes_licenses_and_modes(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.object(package_source, "git_snapshot", return_value=(COMMIT, snapshot())),
        ):
            root = Path(directory)
            first = package_source.package("v0.1.0", root / "first")
            second = package_source.package("v0.1.0", root / "second")
            self.assertEqual(first, second)
            for path in (root / "first").iterdir():
                self.assertEqual(path.read_bytes(), (root / "second" / path.name).read_bytes())
            archive_path = root / "first" / first["archive"]
            digest = hashlib.sha256(archive_path.read_bytes()).hexdigest()
            self.assertEqual(first["sha256"], digest)
            self.assertEqual(first["commit"], COMMIT)
            self.assertEqual(
                (root / "first/SHA256SUMS").read_text(), f"{digest}  {first['archive']}\n"
            )
            with tarfile.open(archive_path) as archive:
                prefix = "libdd-c-v0.1.0/"
                self.assertEqual(archive.extractfile(prefix + "LICENSE").read(), b"License text\n")
                transformed = archive.extractfile(prefix + "vendor/test.c").read()
                self.assertIn(b"Copyright 2026 Example", transformed)
                self.assertNotIn(b"ordinary words", transformed)
                manifest = json.load(archive.extractfile(prefix + "source-manifest.json"))
                self.assertEqual(manifest["git_commit"], COMMIT)
                self.assertEqual(manifest["tag"], "v0.1.0")
                entry = manifest["files"]["vendor/test.c"]
                self.assertEqual(entry["source_sha256"], hashlib.sha256(SOURCE).hexdigest())
                self.assertEqual(entry["sha256"], hashlib.sha256(transformed).hexdigest())
                self.assertEqual(archive.getmember(prefix + "run.sh").mode, 0o755)
                self.assertTrue(all(x.mtime == x.uid == x.gid == 0 for x in archive))

    def test_rejects_invalid_tags_and_existing_output_before_reading_git(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.object(package_source, "git_snapshot") as git,
        ):
            root = Path(directory)
            for tag in ["main", "0.1.0", "v0.1", "v0.1.0-rc.1", "v0.1.0/../other"]:
                with self.subTest(tag=tag), self.assertRaises(ValueError):
                    package_source.package(tag, root / "output")
            with self.assertRaises(ValueError):
                package_source.package("v0.1.0", root)
            git.assert_not_called()

    def test_rejects_unsafe_archive_members(self):
        for name, kind in [("../escape", tarfile.REGTYPE), ("link", tarfile.SYMTYPE)]:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                data = io.BytesIO()
                with tarfile.open(fileobj=data, mode="w") as archive:
                    member = tarfile.TarInfo(name)
                    member.type = kind
                    archive.addfile(member)
                with self.assertRaises(ValueError):
                    package_source.unpack_snapshot(data.getvalue(), Path(directory))

    def test_git_snapshot_uses_resolved_commit_and_rejects_non_regular_entries(self):
        with mock.patch.object(
            package_source.subprocess,
            "check_output",
            side_effect=[COMMIT + "\n", "100644\n100755\n", b"snapshot"],
        ) as git:
            self.assertEqual(package_source.git_snapshot(Path("repository")), (COMMIT, b"snapshot"))
            self.assertEqual(git.call_args.args[0], ["git", "archive", "--format=tar", COMMIT])
        for mode in ["120000", "160000"]:
            with (
                self.subTest(mode=mode),
                mock.patch.object(
                    package_source.subprocess,
                    "check_output",
                    side_effect=[COMMIT + "\n", mode + "\n"],
                ),
                self.assertRaises(ValueError),
            ):
                package_source.git_snapshot(Path("repository"))


if __name__ == "__main__":
    unittest.main()
