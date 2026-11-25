# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Offline regression tests for advisory reporting and review invalidation."""

import contextlib
import copy
import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import check_dependency_advisories as checker

PIN = "a" * 40
ADVISORY = {
    "ghsa_id": "GHSA-fmpg-qc28-5x4x",
    "summary": "Callback issue",
    "html_url": "https://github.com/nanopb/nanopb/security/advisories/GHSA-fmpg-qc28-5x4x",
    "updated_at": "2026-11-11T12:09:53Z",
    "vulnerabilities": [{"vulnerable_version_range": ">= 0.4.9.2"}],
}


class AdvisoryTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.build = self.root / "CMakeLists.txt"
        self.build.write_text("add_library(dependencies pb_encode.c)")
        self.manifest = {
            "files": {"vendor/pb.h": {"sha256": "original"}},
            "components": [
                {
                    "name": "nanopb",
                    "version": "0.4.9.3",
                    "repository": "https://github.com/nanopb/nanopb",
                    "pin": PIN,
                    "advisory_review": {
                        "pin": PIN,
                        "commit": PIN,
                        "github": {
                            ADVISORY["ghsa_id"]: {
                                "updated_at": ADVISORY["updated_at"],
                                "reason": "The decoder is not compiled.",
                            }
                        },
                    },
                }
            ],
        }
        self.manifest["components"][0]["advisory_review"]["context_sha256"] = (
            checker.review_context(self.manifest, self.build)
        )

    def run_main(self, responses=None, error=None, allow_findings=False):
        manifest = self.root / "manifest.json"
        output = self.root / "report/advisories.json"
        manifest.write_text(json.dumps(self.manifest))
        stream = io.StringIO()
        with (
            patch.object(checker, "request_json", side_effect=error or responses),
            contextlib.redirect_stdout(stream),
        ):
            arguments = ["--manifest", str(manifest), "--output", str(output)]
            if allow_findings:
                arguments.append("--allow-findings")
            status = checker.main(arguments)
        report = json.loads(stream.getvalue())
        self.assertEqual(json.loads(output.read_text()), report)
        return status, report

    def responses(self, advisory=None, osv=None):
        return [
            ([copy.deepcopy(advisory or ADVISORY)], False),
            ({"results": [{"vulns": osv or []}]}, False),
        ]

    def test_reviewed_advisory_remains_in_report(self):
        status, report = self.run_main(self.responses())
        self.assertEqual(status, 0)
        advisory = report["components"][0]["github"][0]
        self.assertTrue(advisory["reviewed"])
        self.assertEqual(advisory["review_reason"], "The decoder is not compiled.")

    def test_allow_findings_preserves_report_and_warns_only_on_findings(self):
        for findings in ([], [{"id": ADVISORY["ghsa_id"]}]):
            with (
                self.subTest(findings=findings),
                contextlib.redirect_stderr(io.StringIO()) as errors,
            ):
                status, report = self.run_main(self.responses(osv=findings), allow_findings=True)
                self.assertEqual(status, 0)
                self.assertEqual(
                    report["status"], "review_required" if findings else "no_unreviewed_advisories"
                )
                self.assertEqual("WARNING" in errors.getvalue(), bool(findings))

    def test_allow_findings_does_not_allow_incomplete_checks(self):
        cases = [
            (None, TimeoutError("request timed out")),
            ([([], False), ({"results": []}, False)], None),
        ]
        for responses, error in cases:
            with self.subTest(error=error):
                status, report = self.run_main(responses, error, allow_findings=True)
                self.assertEqual(status, 2)
                self.assertEqual(report["status"], "error")

    def test_pin_commit_revision_and_new_advisory_require_review(self):
        original = copy.deepcopy(self.manifest)
        for change in ("pin", "commit", "revision", "new_advisory", "empty_reason"):
            with self.subTest(change=change):
                self.manifest = copy.deepcopy(original)
                review = self.manifest["components"][0]["advisory_review"]
                advisory = copy.deepcopy(ADVISORY)
                if change in ("pin", "commit"):
                    review[change] = "b" * 40
                elif change == "revision":
                    advisory["updated_at"] = "2026-11-12T00:00:00Z"
                elif change == "new_advisory":
                    advisory["ghsa_id"] = "GHSA-aaaa-bbbb-cccc"
                else:
                    review["github"][ADVISORY["ghsa_id"]]["reason"] = " "
                status, report = self.run_main(self.responses(advisory))
                self.assertEqual(status, 1)
                self.assertEqual(report["status"], "review_required")

    def test_build_or_import_change_invalidates_review(self):
        self.build.write_text("add_library(dependencies pb_encode.c pb_decode.c)")
        status, _ = self.run_main(self.responses())
        self.assertEqual(status, 1)
        self.build.write_text("add_library(dependencies pb_encode.c)")
        self.manifest["files"]["vendor/pb.h"]["sha256"] = "changed"
        status, _ = self.run_main(self.responses())
        self.assertEqual(status, 1)

    def test_github_review_does_not_suppress_osv_finding(self):
        status, report = self.run_main(self.responses(osv=[{"id": ADVISORY["ghsa_id"]}]))
        self.assertEqual(status, 1)
        self.assertTrue(report["components"][0]["osv"])

    def test_withdrawn_advisory_is_not_a_finding(self):
        advisory = {**ADVISORY, "withdrawn_at": "2026-11-12T00:00:00Z"}
        status, report = self.run_main(self.responses(advisory))
        self.assertEqual(status, 0)
        self.assertEqual(report["components"][0]["github"], [])

    def test_tag_is_resolved_and_only_commit_is_sent_to_osv(self):
        component = self.manifest["components"][0]
        component["pin"] = "release/v1.0.0"
        responses = [([], False), ({"sha": PIN}, False), ({"results": [{}]}, False)]
        with patch.object(checker, "request_json", side_effect=responses) as request:
            result = checker.check(self.manifest, self.build)
        self.assertEqual(result[0]["commit"], PIN)
        self.assertIn("/commits/release%2Fv1.0.0", request.call_args_list[1].args[0])
        self.assertEqual(request.call_args.args[1], {"queries": [{"commit": PIN}]})

    def test_tag_retargeting_invalidates_review(self):
        component = self.manifest["components"][0]
        component["pin"] = component["advisory_review"]["pin"] = "v1.0.0"
        responses = self.responses()
        responses.insert(1, ({"sha": "b" * 40}, False))
        status, report = self.run_main(responses)
        self.assertEqual(status, 1)
        self.assertFalse(report["components"][0]["github"][0]["reviewed"])

    def test_github_pagination_is_not_silently_truncated(self):
        responses = [([], True), ([ADVISORY], False), ({"results": [{}]}, False)]
        status, report = self.run_main(responses)
        self.assertEqual(status, 0)
        self.assertEqual(len(report["components"][0]["github"]), 1)
        status, report = self.run_main([([], True)] * 10)
        self.assertEqual(status, 2)
        self.assertIn("incomplete", report["error"])

    def test_incomplete_osv_responses_are_errors_not_warnings(self):
        for body in (
            {},
            {"results": []},
            {"results": [None]},
            {"results": [{}], "error": "unavailable"},
            {"results": [{"error": {"code": 503, "message": "unavailable"}}]},
            {"results": [{"vulnerabilities": [{"id": "CVE-2021-24031"}]}]},
            {"results": [{"vulns": None}]},
            {"results": [{"vulns": [{}]}]},
            {"results": [{"next_page_token": "next"}]},
        ):
            with self.subTest(body=body):
                status, report = self.run_main([([], False), (body, False)])
                self.assertEqual(status, 2)
                self.assertEqual(report["status"], "error")

    def test_malformed_github_responses_are_errors(self):
        for body in ({}, [{}], [{**ADVISORY, "updated_at": None}]):
            with self.subTest(body=body):
                status, report = self.run_main([(body, False)])
                self.assertEqual(status, 2)
                self.assertEqual(report["status"], "error")

    def test_network_failure_writes_error_report(self):
        status, report = self.run_main(error=TimeoutError("request timed out"))
        self.assertEqual(status, 2)
        self.assertEqual(report["error"], "request timed out")

    def test_rejects_non_github_repository_before_network(self):
        self.manifest["components"][0]["repository"] = "https://example.com/project"
        with patch.object(checker, "request_json") as request:
            with self.assertRaisesRegex(ValueError, "GitHub repository URL"):
                checker.check(self.manifest, self.build)
        request.assert_not_called()

    def test_request_is_bounded_and_unauthenticated(self):
        response = io.StringIO("{}")
        response.status = 200
        response.headers = {}
        with patch("urllib.request.urlopen", return_value=response) as open_url:
            self.assertEqual(
                checker.request_json("https://api.osv.dev/v1/querybatch", {}), ({}, False)
            )
        self.assertEqual(open_url.call_args.kwargs, {"timeout": 30})
        self.assertIsNone(open_url.call_args.args[0].get_header("Authorization"))


if __name__ == "__main__":
    unittest.main()
