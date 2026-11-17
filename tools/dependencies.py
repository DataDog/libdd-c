#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Offline integrity/reproduction checks, with an explicit maintenance-only fetch."""

import argparse
import csv
import hashlib
import json
import re
import subprocess
import sys
import tarfile
import urllib.request
from pathlib import Path

import zstd_vendor

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "vendor/manifest.json"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(manifest):
    for name, record in manifest["files"].items():
        path = ROOT / name
        require(not path.is_symlink(), f"Symlink: {name}")
        require(digest(path.read_bytes()) == record["sha256"], f"Checksum mismatch: {name}")
    allowed = set(manifest["files"]) | {
        "vendor/CMakeLists.txt",
        "vendor/README.md",
        "vendor/manifest.json",
    }
    actual = {p.relative_to(ROOT).as_posix() for p in (ROOT / "vendor").rglob("*") if p.is_file()}
    require(actual == allowed, f"Vendor inventory mismatch: {sorted(actual ^ allowed)}")
    with (ROOT / "LICENSE-3rdparty.csv").open(newline="") as source:
        rows = list(csv.DictReader(source))
    expected = [item["inventory"] for item in manifest["components"]]
    require(rows == expected, "LICENSE-3rdparty.csv differs from component inventory")
    for item in manifest["components"]:
        require(item["license_file"] in manifest["files"], f"Missing license: {item['name']}")
    print(f"Verified {len(manifest['files'])} imported files and {len(expected)} components")


def source_bytes(manifest, cache, name):
    data = (cache / name).read_bytes()
    require(digest(data) == manifest["inputs"][name]["sha256"], f"Source checksum mismatch: {name}")
    return data


def fetch(manifest, cache):
    cache.mkdir(parents=True, exist_ok=True)
    for name, record in manifest["inputs"].items():
        path = cache / name
        if path.exists():
            source_bytes(manifest, cache, name)
            continue
        with urllib.request.urlopen(record["url"], timeout=120) as response:
            data = response.read()
        require(digest(data) == record["sha256"], f"Downloaded checksum mismatch: {name}")
        path.write_bytes(data)
        print(f"Fetched and verified {name}")


def prefix_symbols(text):
    mapping = (ROOT / "vendor/symbols.cmake").read_text()
    names = set(re.findall(r"\b(\w+)=ddc_profile_private_\1\b", mapping))
    # These names are mapped only at compile time in the reference import.
    names = {name for name in names if not name.startswith(("rapid", "g_"))} - {
        "ZSTD_resolveExternalRepcodeSearch",
        "ZSTD_resolveExternalSequenceValidation",
    }
    pattern = r"\b(" + "|".join(sorted(names, key=len, reverse=True)) + r")\b"

    return re.sub(pattern, r"ddc_profile_private_\1", text)


def zstd_outputs(manifest, cache):
    archive = source_bytes(manifest, cache, "zstd.tar.gz")
    version = next(item["version"] for item in manifest["components"] if item["name"] == "zstd")
    with zstd_vendor.source_tree(
        archive, version, manifest["zstd_upstream_template_sha256"]
    ) as source:
        require(
            (ROOT / "vendor/licenses/zstd.txt").read_bytes() == (source / "LICENSE").read_bytes(),
            "Upstream Zstd license changed",
        )
        generated = zstd_vendor.generate(source, ROOT / "vendor/maintenance/zstd-in.c")
    return {name: prefix_symbols(text).encode("utf-8") for name, text in generated.items()}


def generate_zstd(manifest, cache):
    for name, data in zstd_outputs(manifest, cache).items():
        (ROOT / name).write_bytes(data)
        manifest["files"][name]["sha256"] = digest(data)
    configuration = "vendor/maintenance/zstd-in.c"
    manifest["files"][configuration]["sha256"] = digest((ROOT / configuration).read_bytes())
    MANIFEST.write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    check(manifest)


def reproduce(manifest, cache):
    inputs = {name: source_bytes(manifest, cache, name) for name in manifest["inputs"]}

    def compare(name, data):
        require((ROOT / name).read_bytes() == data, f"Reproduction mismatch: {name}")

    for name in ("verstable", "rapidhash"):
        header = inputs[f"{name}.h"].replace(b"\r\n", b"\n")
        compare(f"vendor/{name}.h", header)
        license_text = (ROOT / f"vendor/licenses/{name}.txt").read_bytes().strip()
        require(license_text in header, f"License not found upstream: {name}")
    for name in ("pb.h", "pb_common.h", "pb_common.c", "pb_encode.h", "pb_encode.c"):
        text = inputs[name].decode()
        if name == "pb.h":
            old = "/* Enable support for dynamically allocated fields */\n/* #define PB_ENABLE_MALLOC 1 */"
            require(text.count(old) == 1, "nanopb allocation configuration changed")
            text = text.replace(
                old,
                "/* Datadog: miteruby owns allocations; external compiler flags must not enable nanopb allocation. */\n#undef PB_ENABLE_MALLOC",
            )
            old = "/* Disable support for custom streams (support only memory buffers). */\n"
            require(text.count(old) == 1, "nanopb stream configuration changed")
            text = text.replace(
                old,
                old
                + "/* dd-win-prof: enable custom streams for incremental Zstd compression. */\n",
            )
        text = prefix_symbols(text).replace(
            '#include "ddc_profile_private_pb_encode.h"', '#include "pb_encode.h"'
        )
        compare(f"vendor/{name}", text.encode())
    compare("vendor/licenses/nanopb.txt", inputs["nanopb-LICENSE.txt"])
    for name, data in zstd_outputs(manifest, cache).items():
        compare(name, data)
    print("Reproduced all dependency C/header files, Zstd configuration and license texts")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("check", "fetch", "reproduce", "generate-zstd"))
    parser.add_argument("--cache", type=Path, help="Verified upstream input directory")
    args = parser.parse_args()
    if args.command != "check" and args.cache is None:
        parser.error("--cache is required for fetch/reproduce/generate-zstd")
    manifest = json.loads(MANIFEST.read_text())
    if args.command == "generate-zstd":
        generate_zstd(manifest, args.cache)
        return
    check(manifest)
    if args.command == "fetch":
        fetch(manifest, args.cache)
    elif args.command == "reproduce":
        reproduce(manifest, args.cache)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as error:
        print(f"Dependency check failed: {error}", file=sys.stderr)
        sys.exit(1)
