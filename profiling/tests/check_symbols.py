#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Reject unprefixed external definitions across production static archives."""

import argparse
import platform
import re
import subprocess
from pathlib import Path

PUBLIC = {
    "ddc_profile_create",
    "ddc_profile_destroy",
    "ddc_profile_reset",
    "ddc_profile_clear_strings",
    "ddc_profile_record",
    "ddc_profile_serialize",
    "ddc_profile_intern_string",
    "ddc_profile_intern_mapping",
    "ddc_profile_intern_function",
    "ddc_profile_intern_location",
    "ddc_profile_intern_stack",
    "ddc_profile_intern_labels",
}


def dumpbin_definitions(output):
    symbols, compiler_data = set(), set()
    for line in output.splitlines():
        if not re.search(r"\b(?:Weak)?External\s+\|", line) or "UNDEF" in line:
            continue
        symbol = line.split("|", 1)[1].strip().split()[0]
        generated = (
            symbol.startswith("??_C@")
            or re.fullmatch(r"__(?:real|xmm)@[0-9a-fA-F]+", symbol)
            or symbol == "__isa_available_default"
        )
        if generated and "()" not in line:
            compiler_data.add(symbol)
        else:
            symbols.add(symbol)
    return symbols, compiler_data


def audit(symbols):
    bad = sorted(s for s in symbols if s not in PUBLIC and not s.startswith("ddc_profile_private_"))
    missing = sorted(PUBLIC - symbols)
    if bad or missing:
        raise SystemExit(f"Unexpected definitions: {bad}; missing public definitions: {missing}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", nargs="*")
    tools = parser.add_mutually_exclusive_group()
    tools.add_argument("--nm", default="/usr/bin/nm" if platform.system() == "Darwin" else "nm")
    tools.add_argument("--dumpbin")
    tools.add_argument("--dumpbin-output", type=Path)
    args = parser.parse_args()
    if not args.archive and not args.dumpbin_output:
        parser.error("archive is required unless --dumpbin-output is supplied")
    compiler_data = set()
    if args.dumpbin or args.dumpbin_output:
        output = (
            args.dumpbin_output.read_text(encoding="utf-8-sig")
            if args.dumpbin_output
            else subprocess.check_output([args.dumpbin, "/symbols", *args.archive], text=True)
        )
        symbols, compiler_data = dumpbin_definitions(output)
    else:
        darwin = platform.system() == "Darwin"
        flags = ["-gU"] if darwin else ["-g", "--defined-only"]
        output = subprocess.check_output([args.nm, *flags, *args.archive], text=True)
        symbols = set()
        for line in output.splitlines():
            columns = line.split()
            if len(columns) < 3 or len(columns[-2]) != 1:
                continue
            symbol = columns[-1]
            if darwin and symbol.startswith("_"):
                symbol = symbol[1:]
            symbols.add(symbol)
    audit(symbols)
    print(
        f"{len(PUBLIC)} public and {len(symbols - PUBLIC)} private definitions; "
        f"{len(compiler_data)} MSVC compiler-data definitions; no generic vendor exports"
    )


if __name__ == "__main__":
    main()
