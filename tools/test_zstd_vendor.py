# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Checks for the deliberately limited Zstd declaration extractor."""

import unittest

import zstd_vendor

UPSTREAM = """/* Test license. */
typedef struct ZSTD_CCtx_s ZSTD_CCtx;
ZSTDLIB_STATIC_API size_t ZSTD_estimateCCtxSize(int maxCompressionLevel);
ZSTDLIB_STATIC_API ZSTD_CCtx* ZSTD_initStaticCCtx(void* workspace, size_t workspaceSize);
ZSTDLIB_API size_t ZSTD_compressCCtx(ZSTD_CCtx* cctx,
                                   void* dst, size_t dstCapacity,
                                   const void* src, size_t srcSize,
                                   int compressionLevel);
ZSTDLIB_API unsigned ZSTD_isError(size_t result);
ZSTDLIB_API unsigned ZSTD_unwantedAPI(void);
"""


class HeaderTests(unittest.TestCase):
    def test_selects_declarations_without_rewriting_types(self):
        header = zstd_vendor.minimal_header(UPSTREAM)
        self.assertTrue(header.startswith("/* Test license. */"))
        self.assertIn("typedef struct ZSTD_CCtx_s ZSTD_CCtx;", header)
        self.assertIn(
            "size_t ZSTD_compressCCtx(ZSTD_CCtx* cctx,\n"
            "                                   void* dst, size_t dstCapacity,\n"
            "                                   const void* src, size_t srcSize,\n"
            "                                   int compressionLevel);",
            header,
        )
        self.assertNotIn("ZSTD_unwantedAPI", header)
        self.assertNotIn("ZSTDLIB_", header)
        self.assertIn('extern "C" {', header)

    def test_rejects_missing_or_ambiguous_declarations(self):
        declaration = "ZSTDLIB_API unsigned ZSTD_isError(size_t result);"
        for replacement in ("", declaration + "\n" + declaration):
            with self.subTest(replacement=replacement):
                source = UPSTREAM.replace(declaration, replacement)
                with self.assertRaisesRegex(ValueError, "ZSTD_isError declaration"):
                    zstd_vendor.minimal_header(source)

    def test_rejects_missing_semicolon_instead_of_consuming_next_declaration(self):
        source = UPSTREAM.replace("ZSTD_isError(size_t result);", "ZSTD_isError(size_t result)")
        with self.assertRaisesRegex(ValueError, "ZSTD_isError declaration"):
            zstd_vendor.minimal_header(source)


if __name__ == "__main__":
    unittest.main()
