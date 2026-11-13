#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Check COFF definition classification and namespace rejection."""
import unittest

import check_symbols as checker


def function(name):
    return f"001 00000000 SECT1 notype () External | {name}\n"


class CoffSymbolsTest(unittest.TestCase):
    def test_definitions_and_compiler_data(self):
        output = "".join(function(name) for name in checker.PUBLIC)
        output += function("ddc_profile_private_ZSTD_compress")
        output += "002 00000000 UNDEF notype External | malloc\n"
        output += "003 00000000 SECT2 notype Static | External_local\n"
        for name in ("??_C@_00CNPNBAHC@@", "__real@3feccccccccccccd",
                     "__xmm@0000000100000001", "__isa_available_default"):
            output += f"004 00000000 SECT3 notype External | {name}\n"
        symbols, generated = checker.dumpbin_definitions(output)
        checker.audit(symbols)
        self.assertEqual(symbols, checker.PUBLIC | {"ddc_profile_private_ZSTD_compress"})
        self.assertEqual(len(generated), 4)

    def test_unprefixed_functions_rejected(self):
        for name in ("ZSTD_compress", "__isa_available_default"):
            with self.subTest(name=name):
                symbols, _ = checker.dumpbin_definitions(function(name))
                with self.assertRaisesRegex(SystemExit, name):
                    checker.audit(checker.PUBLIC | symbols)

    def test_missing_public_definition_rejected(self):
        with self.assertRaisesRegex(SystemExit, "ddc_profile_create"):
            checker.audit(checker.PUBLIC - {"ddc_profile_create"})


if __name__ == "__main__":
    unittest.main()
