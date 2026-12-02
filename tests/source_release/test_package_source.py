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


def make_snapshot(entries):
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode="w") as archive:
        for name, contents, mode in entries:
            member = tarfile.TarInfo(name)
            member.size, member.mode, member.mtime = len(contents), mode, 12345
            archive.addfile(member, io.BytesIO(contents))
    return data.getvalue()


def snapshot():
    return make_snapshot(
        [
            ("vendor/test.c", SOURCE, 0o644),
            ("LICENSE", b"License text\n", 0o644),
            ("profiling/examples/run.sh", b"#!/bin/sh\nexit 0\n", 0o755),
        ]
    )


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
                self.assertEqual(
                    archive.getmember(prefix + "profiling/examples/run.sh").mode, 0o755
                )
                self.assertTrue(all(x.mtime == x.uid == x.gid == 0 for x in archive))

    def test_allowlist_includes_required_files_and_excludes_internal_paths(self):
        included = [
            "VERSION",
            "CMakeLists.txt",
            "LICENSE",
            "NOTICE",
            "LICENSE-3rdparty.csv",
            "README.md",
            "cmake/Sanitizers.cmake",
            "profiling/CMakeLists.txt",
            "profiling/README.md",
            "profiling/include/ddc/profiling.h",
            "profiling/src/profile_aggregation.c",
            "profiling/examples/CMakeLists.txt",
            "profiling/examples/profile.c",
            "profiling/examples/profile.cpp",
            "vendor/CMakeLists.txt",
            "vendor/symbols.cmake",
            "vendor/README.md",
            "vendor/manifest.json",
            "vendor/licenses/zstd.txt",
            "vendor/zstd.c",
            "vendor/zstd.h",
        ]
        excluded = [
            ".gitlab-ci.yml",
            "ci/Dockerfile",
            "ci/release-source.sh",
            ".github/CODEOWNERS",
            ".github/PULL_REQUEST_TEMPLATE.md",
            ".agents/skills/release/SKILL.md",
            "AGENTS.md",
            "CONTRIBUTING.md",
            "DEPENDENCIES.md",
            "repository.datadog.yml",
            ".gitleaks.toml",
            ".gitignore",
            ".gitattributes",
            ".clang-format",
            ".clang-tidy",
            "pyproject.toml",
            "tools/package_source.py",
            "tests/vendor/smoke.c",
            "tests/sanitizers/.gitlab-ci.yml",
            "profiling/architecture.md",
            "profiling/src/.clang-tidy",
            "profiling/tests/test.c",
            "profiling/tests/consumer/go.mod",
            "vendor/.clang-format",
            "vendor/maintenance/zstd-in.c",
            "vendor/extra/helper.py",
            "untracked-root-file.txt",
        ]
        entries = [
            (name, SOURCE if name.endswith((".c", ".h")) else b"content\n", 0o644)
            for name in included + excluded
        ]
        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.object(
                package_source, "git_snapshot", return_value=(COMMIT, make_snapshot(entries))
            ),
        ):
            root = Path(directory)
            metadata = package_source.package("v0.2.0", root / "out")
            prefix = "libdd-c-v0.2.0/"
            with tarfile.open(root / "out" / metadata["archive"]) as archive:
                members = {member.name for member in archive.getmembers()}
                expected = {prefix + name for name in included} | {prefix + "source-manifest.json"}
                self.assertEqual(members, expected)
                for path in excluded:
                    self.assertNotIn(prefix + path, members)
                manifest = json.load(archive.extractfile(prefix + "source-manifest.json"))
                self.assertEqual(set(manifest["files"]), set(included))

    def test_rejects_snapshot_with_no_release_files(self):
        data = make_snapshot([(".gitlab-ci.yml", b"stages: []\n", 0o644)])
        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.object(package_source, "git_snapshot", return_value=(COMMIT, data)),
            self.assertRaises(ValueError),
        ):
            package_source.package("v0.1.0", Path(directory) / "out")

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
