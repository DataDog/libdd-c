#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Export selected source files with ordinary C comment bodies removed from release copies."""

import argparse
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

CLANG_VERSION = "20.1.8"
NOTICE = re.compile(
    r"copyright|©|\(c\)\s*\d{4}|licen[cs]e|spdx|redistribution|permission|warranty|rights reserved|public domain",
    re.I,
)
RELEASE_MANIFEST = "source-manifest.json"
RAW_TOKEN = re.compile(
    r"^([a-z_][a-z_0-9]*) '(.*?)'\t(.*?)\tLoc=<<stdin>:(\d+):(\d+)>\n", re.M | re.S
)


class Token(NamedTuple):
    kind: str
    value: str
    flags: str
    offset: int
    line: int


def check_clang():
    result = subprocess.run(
        ["clang", "--version"], capture_output=True, encoding="utf-8", timeout=60, check=True
    )
    match = re.search(r"clang version ([\d.]+)", result.stdout)
    if not match or match[1] != CLANG_VERSION:
        raise ValueError(f"Use Clang {CLANG_VERSION} from the pinned toolchain")


def clang_tokens(source, language):
    data = source.replace("\r\n", "\n").replace("\r", "\n").encode("utf-8")
    standard = "c11" if language == "c" else "c++17"
    result = subprocess.run(
        ["clang", "-cc1", "-dump-raw-tokens", f"-std={standard}", "-x", language, "-"],
        input=data,
        capture_output=True,
        timeout=60,
        check=False,
    )
    if result.returncode:
        raise ValueError("Clang raw lexing failed")
    dump = result.stderr.decode("utf-8")
    line_offsets = [0] + [match.end() for match in re.finditer(b"\n", data)]
    tokens = []
    cursor = 0
    for match in RAW_TOKEN.finditer(dump):
        if match.start() != cursor:
            raise ValueError("Unrecognized Clang raw-lexer output")
        cursor = match.end()
        kind, value, flags, line, column = match.groups()
        line, column = int(line), int(column)
        if not 1 <= line <= len(line_offsets) or column < 1:
            raise ValueError("Invalid Clang token location")
        offset = line_offsets[line - 1] + column - 1
        if offset > len(data) or tokens and offset <= tokens[-1].offset:
            raise ValueError("Invalid Clang token location")
        tokens.append(Token(kind, value, flags, offset, line))
    if cursor != len(dump):
        raise ValueError("Unrecognized Clang raw-lexer output")
    return data, tokens


def directive_flags(tokens):
    starts_line = True
    directive = False
    for token in tokens:
        whitespace = token.kind == "unknown" and token.value.isspace()
        if token.kind == "hash" and starts_line:
            directive = True
        yield directive
        if whitespace and ("\n" in token.value or "\r" in token.value):
            starts_line = True
            directive = False
        elif token.kind != "comment" and not whitespace:
            starts_line = False


def notice_group_indices(tokens):
    protected = set()
    group = []

    def finish():
        if any(
            tokens[index].kind == "comment" and NOTICE.search(tokens[index].value)
            for index in group
        ):
            protected.update(group)
        group.clear()

    for index, token in enumerate(tokens):
        if token.kind == "comment" or token.kind == "unknown" and token.value.isspace():
            group.append(index)
        else:
            finish()
    finish()
    return protected


def minify(source):
    check_clang()
    data, tokens = clang_tokens(source, "c++")
    directives = list(directive_flags(tokens))
    notices = notice_group_indices(tokens)
    output = []
    for index, token in enumerate(tokens):
        end = tokens[index + 1].offset if index + 1 < len(tokens) else len(data)
        raw = data[token.offset : end]
        if not directives[index] and index not in notices:
            if token.kind == "comment":
                # Empty comments retain token boundaries and physical line numbers.
                raw = b"/*" + b"\n" * raw.count(b"\n") + b"*/"
            elif (
                token.kind == "unknown" and token.value.isspace() and "[UnClean=" not in token.flags
            ):
                newlines = raw.count(b"\n")
                raw = b"\n" * newlines if newlines else b" "
        output.append(raw)
    prefix = data[: tokens[0].offset] if tokens else data
    return (prefix + b"".join(output)).decode("utf-8")


def raw_tokens(source, language):
    data, lexed = clang_tokens(source, language)
    tokens = []
    separated = False
    for index, (token, directive) in enumerate(zip(lexed, directive_flags(lexed))):
        whitespace = token.kind == "unknown" and token.value.isspace()
        if directive:
            # Raw lexing cannot recognize contextual header names, so preserve directives exactly.
            end = lexed[index + 1].offset if index + 1 < len(lexed) else len(data)
            tokens.append(("directive", data[token.offset : end], token.line))
            separated = token.kind == "comment" or whitespace
        elif token.kind == "comment" or whitespace:
            separated = True
        else:
            tokens.append((token.kind, token.value, separated if tokens else False, token.line))
            separated = False
    return tokens


def verify_tokens(before, after):
    for language in ("c", "c++"):
        if raw_tokens(before, language) != raw_tokens(after, language):
            raise ValueError(
                "Comment removal changed tokens, macro spacing, directives or line numbers"
            )


def export_sources(paths, output, root=None):
    root = (Path.cwd() if root is None else Path(root)).resolve()
    output = Path(output)
    if output.exists():
        raise ValueError(f"Output directory already exists: {output}")
    records = {}
    files = []
    for path in sorted(map(Path, paths), key=Path.as_posix):
        name = path.as_posix()
        if (
            not path.parts
            or path.is_absolute()
            or ".." in path.parts
            or path.parts[0] == RELEASE_MANIFEST
        ):
            raise ValueError(f"Expected a relative input path: {path}")
        if name in records:
            raise ValueError(f"Duplicate input: {path}")
        source = root / path
        if not source.is_file() or source.is_symlink() or not source.resolve().is_relative_to(root):
            raise ValueError(f"Input must be a regular file inside the source root: {path}")
        data = source.read_bytes()
        exported = data
        if path.suffix in (".c", ".h"):
            text = data.decode("utf-8")
            minified = minify(text)
            try:
                verify_tokens(text, minified)
            except ValueError as error:
                raise ValueError(f"{path}: {error}") from None
            exported = minified.encode("utf-8")
        records[name] = {
            "source_sha256": hashlib.sha256(data).hexdigest(),
            "sha256": hashlib.sha256(exported).hexdigest(),
        }
        files.append((path, source, exported))

    if not files:
        raise ValueError("At least one input file is required")
    recipe = Path(__file__).read_text(encoding="utf-8").encode("utf-8")
    manifest = {
        "format": 1,
        "minifier": {"name": "clang", "version": CLANG_VERSION, "mode": "raw-lexer"},
        "recipe_sha256": hashlib.sha256(recipe).hexdigest(),
        "files": records,
    }
    output.mkdir(parents=True)
    for path, source, data in files:
        destination = output / path
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)
        shutil.copymode(source, destination)
    (output / RELEASE_MANIFEST).write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="New source-bundle directory")
    parser.add_argument(
        "files", nargs="+", type=Path, help="Files relative to the current directory"
    )
    args = parser.parse_args()
    manifest = export_sources(args.files, args.output)
    print(f"Exported {len(manifest['files'])} files to {args.output}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"Source export failed: {error}", file=sys.stderr)
        sys.exit(1)
