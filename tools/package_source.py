# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

"""Package an immutable Git snapshot as a compact source release."""

import argparse
import gzip
import hashlib
import io
import json
import re
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path, PurePosixPath

from tools.source_release import RELEASE_MANIFEST, export_sources

TAG = re.compile(r"v[0-9]+\.[0-9]+\.[0-9]+\Z")
RELEASE_FILES = frozenset(
    {
        "CMakeLists.txt",
        "LICENSE",
        "LICENSE-3rdparty.csv",
        "NOTICE",
        "README.md",
        "VERSION",
        "profiling/CMakeLists.txt",
        "profiling/README.md",
        "vendor/CMakeLists.txt",
        "vendor/README.md",
        "vendor/manifest.json",
        "vendor/symbols.cmake",
    }
)
RELEASE_DIRECTORIES = (
    PurePosixPath("cmake"),
    PurePosixPath("profiling/examples"),
    PurePosixPath("profiling/include"),
    PurePosixPath("profiling/src"),
    PurePosixPath("vendor/licenses"),
)


def is_release_path(path):
    posix = PurePosixPath(path.as_posix())
    if any(part.startswith(".") for part in posix.parts):
        return False
    if posix.as_posix() in RELEASE_FILES:
        return True
    if any(posix.is_relative_to(directory) for directory in RELEASE_DIRECTORIES):
        return True
    return len(posix.parts) == 2 and posix.parts[0] == "vendor" and posix.suffix in {".c", ".h"}


def git_snapshot(root):
    commit = subprocess.check_output(
        ["git", "rev-parse", "--verify", "HEAD^{commit}"], cwd=root, text=True
    ).strip()
    modes = subprocess.check_output(
        ["git", "ls-tree", "-r", "--format=%(objectmode)", commit], cwd=root, text=True
    ).splitlines()
    if any(mode not in {"100644", "100755"} for mode in modes):
        raise ValueError("Source releases do not support symlinks or submodules")
    data = subprocess.check_output(["git", "archive", "--format=tar", commit], cwd=root)
    return commit, data


def unpack_snapshot(data, destination):
    paths = []
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for member in archive:
            path = PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts:
                raise ValueError("Invalid Git archive path")
            if member.isdir():
                continue
            if not member.isfile():
                raise ValueError("Source releases require regular files")
            target = destination.joinpath(*path.parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.extractfile(member) as source:
                target.write_bytes(source.read())
            target.chmod(0o755 if member.mode & 0o111 else 0o644)
            paths.append(Path(*path.parts))
    return paths


def package(tag, output, root=None):
    if not TAG.fullmatch(tag):
        raise ValueError("Expected a stable vX.Y.Z tag")
    output = Path(output)
    if output.exists():
        raise ValueError(f"Output already exists: {output}")
    commit, data = git_snapshot(Path.cwd() if root is None else root)
    prefix = f"libdd-c-{tag}"
    name = f"{prefix}-source.tar.gz"
    with tempfile.TemporaryDirectory() as temporary:
        temporary = Path(temporary)
        snapshot = temporary / "snapshot"
        paths = [path for path in unpack_snapshot(data, snapshot) if is_release_path(path)]
        exported = temporary / prefix
        manifest = export_sources(paths, exported, root=snapshot)
        manifest.update({"git_commit": commit, "tag": tag})
        (exported / RELEASE_MANIFEST).write_bytes((json.dumps(manifest, indent=2) + "\n").encode())
        staged = temporary / name
        with (
            staged.open("wb") as raw,
            gzip.GzipFile(fileobj=raw, filename="", mode="wb", mtime=0) as compressed,
            tarfile.open(fileobj=compressed, mode="w") as archive,
        ):
            for path in sorted(exported.rglob("*")):
                if not path.is_file():
                    continue
                info = archive.gettarinfo(
                    path, arcname=f"{prefix}/{path.relative_to(exported).as_posix()}"
                )
                info.uid = info.gid = info.mtime = 0
                info.uname = info.gname = ""
                info.mode = 0o755 if info.mode & 0o111 else 0o644
                with path.open("rb") as source:
                    archive.addfile(info, source)
        digest = hashlib.sha256(staged.read_bytes()).hexdigest()
        output.mkdir(parents=True)
        shutil.copyfile(staged, output / name)
    (output / "SHA256SUMS").write_text(f"{digest}  {name}\n", encoding="utf-8")
    metadata = {"format": 1, "tag": tag, "commit": commit, "archive": name, "sha256": digest}
    (output / "release.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        metadata = package(args.tag, args.output)
    except (OSError, ValueError, subprocess.SubprocessError, tarfile.TarError) as error:
        parser.exit(1, f"Source packaging failed: {error}\n")
    print(f"Packaged {metadata['commit']} as {metadata['archive']}")


if __name__ == "__main__":
    main()
