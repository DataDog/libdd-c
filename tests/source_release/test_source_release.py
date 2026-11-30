# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools import source_release

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = {
    "platform branches": "#define VALUE 7\n#if defined(_WIN32)\nint windows=VALUE;\n#else\nint posix=VALUE;\n#endif\n",
    "strings": "const char *s=\"https://example.test/ /* literal */\"; char c='/'; /* remove */\n",
    "token separation": "int/**/value; int f(int x) { return x +/**/+x; }\n",
    "function and object macros": "#define OBJECT /**/ (3)\n#define FUNCTION(x) ((x) + 3)\n",
    "macro continuation": "#define ADD(x) ((x) /* remove */ \\\n + 1)\n",
    "multiline macro comment": "#define VALUE 1 /* two\nlines */ + 2\n",
    "line-comment continuation": "// remove both lines \\\nint hidden;\nint visible;\n",
    "license": "/* Copyright 2026 Example. All rights reserved. */\n/* remove */\nint value;\n",
    "split comment delimiter": "int value; /\\\n* remove */\n",
    "split comment terminator": "int before; /* remove*\\\n/ int after;\n",
    "macro operators": "#define STRING(a) #a\n#define JOIN(a,b) a##b\nint value=__LINE__;\n",
    "null directives": "#\nint value;\n# /* remove */\n",
    "continued string": 'const char *s="ab\\\ncd";\n',
    "CRLF line-comment continuation": "// remove both lines \\\r\nint hidden;\r\nint visible;\r\n",
    "nonrecursive splice": "#define UNUSED " + "\\" * 2 + "\n\nint visible;\n",
    "backslash comment barrier": "#define UNUSED \\ /* remove */\nint visible;\n",
}


class MinifyTests(unittest.TestCase):
    def test_removes_comments_without_expanding_macros(self):
        source = FIXTURES["platform branches"] + "/* remove */\n"
        result = source_release.minify(source)
        self.assertNotIn("remove", result)
        self.assertIn("#define VALUE 7", result)
        self.assertIn("#if defined(_WIN32)", result)
        self.assertIn("int windows=VALUE;", result)
        self.assertIn("int posix=VALUE;", result)

    def test_crlf_line_comment_continuation(self):
        result = source_release.minify(FIXTURES["CRLF line-comment continuation"])
        self.assertNotIn("hidden", result)
        self.assertIn("int visible;", result)

    def test_keeps_notices(self):
        notices = [
            "/* Copyright 2026 Example. */",
            "// SPDX-License-Identifier: BSD-3-Clause",
            "/* Redistribution and use in source and binary forms */",
            "/* Permission is hereby granted to use this software. */",
            "/* No warranty. */",
        ]
        for notice in notices:
            with self.subTest(notice=notice):
                self.assertIn(notice, source_release.minify(notice + "\nint value;\n"))

    def test_keeps_contiguous_notice_comments(self):
        source = (
            "// Copyright 2026 Example\n"
            "// Keep this additional attribution text.\n"
            "// Do not remove this clause.\n\nint value;\n"
        )
        self.assertEqual(source_release.minify(source), source)

    def test_preserves_line_numbers(self):
        source = "\nint first; /* two\nlines */\n\nint line = __LINE__;\n"
        result = source_release.minify(source)
        self.assertEqual(source.count("\n"), result.count("\n"))
        source_release.verify_tokens(source, result)

    def test_preserves_preprocessor_spelling(self):
        for source in [
            "#include <a  b.h>\n",
            "#include <a/**/b.h>\n",
            "#include <a//b.h>\n",
            "#define HEADER <a  b.h>\n#include HEADER\n",
            "#if __has_include(<a  b.h>)\n#endif\n",
            "%:include <a  b.h>\n",
        ]:
            with self.subTest(source=source):
                self.assertEqual(source_release.minify(source), source)
        source = "/* remove */ #include <a  b.h>\n"
        result = source_release.minify(source)
        self.assertTrue(result.endswith("#include <a  b.h>\n"))
        source_release.verify_tokens(source, result)

    def test_idempotent(self):
        for name, source in FIXTURES.items():
            with self.subTest(name=name):
                result = source_release.minify(source)
                self.assertEqual(result, source_release.minify(result))

    def test_requires_pinned_tool(self):
        with mock.patch.object(
            source_release.subprocess, "run", return_value=mock.Mock(stdout="clang version 0")
        ):
            with self.assertRaisesRegex(ValueError, "Use Clang"):
                source_release.minify("int value;")

    def test_unrecognized_lexer_output_is_rejected(self):
        with mock.patch.object(
            source_release.subprocess,
            "run",
            return_value=mock.Mock(returncode=0, stderr=b"unexpected output"),
        ):
            with self.assertRaisesRegex(ValueError, "Unrecognized Clang"):
                source_release.clang_tokens("int value;", "c")

    @unittest.skipUnless(shutil.which("clang"), "Needs Clang's raw lexer")
    def test_preserves_tokens_and_macro_spacing(self):
        for name, source in FIXTURES.items():
            with self.subTest(name=name):
                source_release.verify_tokens(source, source_release.minify(source))

    @unittest.skipUnless(shutil.which("clang"), "Needs Clang's raw lexer")
    def test_preserves_vendor_tokens_in_all_platform_branches(self):
        for path in sorted((ROOT / "vendor").glob("*")):
            if path.suffix in (".c", ".h"):
                with self.subTest(name=path.name):
                    source = path.read_text(encoding="utf-8")
                    source_release.verify_tokens(source, source_release.minify(source))

    @unittest.skipUnless(shutil.which("clang"), "Needs Clang's raw lexer")
    def test_rejects_token_spacing_and_directive_changes(self):
        for before, after in [
            ("int value;\n", "int other;\n"),
            ("#define F(x) x\n", "#define F (x) x\n"),
            ("#define VALUE 7\nint value;\n", "#define VALUE 7 int value;\n"),
            ("#if 0\nint hidden;\n#endif\n", "#if 0\n#endif\n"),
            ("#include <a  b.h>\n", "#include <a b.h>\n"),
            ("\nint value;\n", "int value;\n"),
        ]:
            with self.subTest(before=before):
                with self.assertRaisesRegex(ValueError, "changed tokens"):
                    source_release.verify_tokens(before, after)


class ExportTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        (self.root / "vendor").mkdir()
        self.source = self.root / "vendor/example.c"
        self.source.write_bytes(
            b"/* Copyright Example. */\nint before;\n/* remove */\nint value;\n"
        )
        self.license = self.root / "LICENSE"
        self.license.write_bytes(b"License text\r\n")

    @unittest.skipUnless(shutil.which("clang"), "Needs Clang's raw lexer")
    def test_export_is_non_destructive_and_repeatable(self):
        original = self.source.read_bytes()
        expected_files = ["LICENSE", "vendor/example.c"]
        manifests = []
        for name, paths in [("first", expected_files), ("second", list(reversed(expected_files)))]:
            output = self.root / name
            manifest = source_release.export_sources(paths, output, self.root)
            self.assertEqual(self.source.read_bytes(), original)
            self.assertEqual((output / "LICENSE").read_bytes(), self.license.read_bytes())
            self.assertNotIn(b"remove", (output / "vendor/example.c").read_bytes())
            for path, record in manifest["files"].items():
                self.assertEqual(
                    record["source_sha256"],
                    hashlib.sha256((self.root / path).read_bytes()).hexdigest(),
                )
                self.assertEqual(
                    record["sha256"], hashlib.sha256((output / path).read_bytes()).hexdigest()
                )
            manifests.append((output / source_release.RELEASE_MANIFEST).read_bytes())
        self.assertEqual(manifests[0], manifests[1])
        self.assertEqual(json.loads(manifests[0])["minifier"]["mode"], "raw-lexer")

    @unittest.skipUnless(shutil.which("clang"), "Needs Clang's raw lexer")
    def test_rejects_changed_tokens_before_creating_output(self):
        output = self.root / "output"
        with mock.patch.object(source_release, "minify", return_value="int other;\n"):
            with self.assertRaisesRegex(ValueError, "changed tokens"):
                source_release.export_sources(["vendor/example.c"], output, self.root)
        self.assertFalse(output.exists())

    @unittest.skipUnless(shutil.which("clang"), "Needs the pinned Clang toolchain")
    def test_exported_zstd_compiles_and_links_for_c_and_cpp(self):
        output = self.root / "output"
        source_release.export_sources(["vendor/zstd.c", "vendor/zstd.h"], output, ROOT)
        flags = []
        if sys.platform == "darwin":
            sdk = subprocess.check_output(["xcrun", "--show-sdk-path"], encoding="utf-8").strip()
            flags = ["-isysroot", sdk]
        obj = self.root / "zstd.o"
        subprocess.run(
            [
                "clang",
                *flags,
                "-std=c11",
                "-O1",
                "-c",
                str(output / "vendor/zstd.c"),
                "-o",
                str(obj),
            ],
            check=True,
            capture_output=True,
            timeout=60,
        )
        consumer = self.root / "consumer.c"
        consumer.write_text(
            '#include "zstd.h"\nint main(void) { return ddc_profile_private_ZSTD_isError(0); }\n',
            encoding="utf-8",
        )
        for language, compiler, standard in [("c", "clang", "c11"), ("c++", "clang++", "c++17")]:
            executable = self.root / ("consumer-cpp" if language == "c++" else "consumer-c")
            with self.subTest(language=language):
                subprocess.run(
                    [
                        compiler,
                        *flags,
                        f"-std={standard}",
                        "-I",
                        str(output / "vendor"),
                        "-x",
                        language,
                        str(consumer),
                        "-x",
                        "none",
                        str(obj),
                        "-o",
                        str(executable),
                    ],
                    check=True,
                    capture_output=True,
                    timeout=60,
                )
                subprocess.run([str(executable)], check=True, capture_output=True, timeout=60)

    def test_rejects_existing_output(self):
        with self.assertRaisesRegex(ValueError, "already exists"):
            source_release.export_sources(["vendor/example.c"], self.root, self.root)
        self.assertTrue(self.source.exists())

    def test_rejects_invalid_inputs_before_creating_output(self):
        for paths in [
            [],
            ["."],
            ["../outside.c"],
            [str(self.source)],
            ["source-manifest.json"],
            ["source-manifest.json/child"],
            ["LICENSE", "LICENSE"],
        ]:
            with self.subTest(paths=paths):
                output = self.root / "output"
                with self.assertRaises(ValueError):
                    source_release.export_sources(paths, output, self.root)
                self.assertFalse(output.exists())

    def test_missing_input_does_not_create_output(self):
        output = self.root / "output"
        with self.assertRaisesRegex(ValueError, "regular file"):
            source_release.export_sources(["LICENSE", "missing.c"], output, self.root)
        self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
