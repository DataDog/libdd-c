# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
COMMIT = "a" * 40


@unittest.skipUnless(os.name == "posix", "publisher runs in Linux CI")
class PublishTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        curl = self.bin / "curl"
        fixture = ROOT / "tests/source_release/fake_curl.py"
        curl.write_text(
            f'#!/bin/sh\nexec {shlex.quote(sys.executable)} {shlex.quote(str(fixture))} "$@"\n'
        )
        curl.chmod(0o755)
        sts = self.bin / "dd-octo-sts"
        shutil.copyfile(ROOT / "tests/source_release/fake_sts.sh", sts)
        sts.chmod(0o755)
        self.tokens = self.root / "tokens"
        self.tokens.mkdir()
        self.sts_log = self.root / "sts.log"
        self.artifacts = self.root / "artifacts"
        self.artifacts.mkdir()
        self.archive = self.artifacts / "libdd-c-v0.1.0-source.tar.gz"
        self.archive.write_bytes(b"test archive")
        digest = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        self.metadata = {
            "format": 1,
            "tag": "v0.1.0",
            "commit": COMMIT,
            "archive": self.archive.name,
            "sha256": digest,
        }
        (self.artifacts / "release.json").write_text(json.dumps(self.metadata))
        (self.artifacts / "SHA256SUMS").write_text(f"{digest}  {self.archive.name}\n")
        self.log = self.root / "curl.jsonl"
        self.env = dict(
            os.environ,
            PATH=str(self.bin) + os.pathsep + os.environ["PATH"],
            GITHUB_TOKEN="test-only",
            CI_COMMIT_SHA=COMMIT,
            CI_COMMIT_TAG="v0.1.0",
            CURL_LOG=str(self.log),
            STS_LOG=str(self.sts_log),
            TMPDIR=str(self.tokens),
            CI_PROJECT_PATH="DataDog/libdd-c",
            CI_PIPELINE_SOURCE="push",
            CI_COMMIT_REF_PROTECTED="true",
        )
        for key in [
            "REMOTE_COMMIT",
            "RELEASE_STATUS",
            "ANNOTATED_TAG",
            "MISSING_TAG",
            "EXISTING_RELEASE",
            "FAIL_CREATE",
            "BAD_CREATE",
            "FAIL_UPLOAD",
            "BAD_UPLOAD",
            "MINT_FAILURE",
            "REVOKE_FAILURE",
        ]:
            self.env.pop(key, None)

    def publish(self, wrapper=False, **environment):
        script = "ci/release-source.sh" if wrapper else "ci/publish-source-release.sh"
        result = subprocess.run(
            ["bash", str(ROOT / script), str(self.artifacts)],
            env=dict(self.env, **environment),
            cwd=ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertNotIn("test-only", result.stdout + result.stderr)
        calls = (
            [json.loads(x) for x in self.log.read_text().splitlines()] if self.log.exists() else []
        )
        return result, calls

    def test_only_creates_draft_and_uploads_source_and_checksum(self):
        for annotated in ["", "true"]:
            with self.subTest(annotated=annotated):
                self.log.unlink(missing_ok=True)
                result, calls = self.publish(ANNOTATED_TAG=annotated)
                self.assertEqual(result.returncode, 0, result.stderr)
                posts = [x for x in calls if x["method"] == "POST"]
                self.assertEqual(len(posts), 3)
                self.assertTrue(posts[0]["data"]["draft"])
                self.assertFalse(posts[0]["data"]["prerelease"])
                self.assertEqual(posts[0]["data"]["target_commitish"], COMMIT)
                self.assertEqual(
                    [x["data"] for x in posts[1:]], ["@" + self.archive.name, "@SHA256SUMS"]
                )
                self.assertIn("Created draft release", result.stdout)

    def test_refuses_wrong_or_missing_github_tag(self):
        for environment in [{"REMOTE_COMMIT": "c" * 40}, {"MISSING_TAG": "true"}]:
            with self.subTest(environment=environment):
                self.log.unlink(missing_ok=True)
                result, calls = self.publish(**environment)
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(calls)
                self.assertTrue(all(x["method"] == "GET" for x in calls))

    def test_refuses_existing_drafts_published_releases_and_lookup_errors(self):
        for environment in [
            {"EXISTING_RELEASE": "draft"},
            {"EXISTING_RELEASE": "published"},
            {"EXISTING_RELEASE": "later"},
            {"RELEASE_STATUS": "403"},
            {"RELEASE_STATUS": "500"},
        ]:
            with self.subTest(environment=environment):
                self.log.unlink(missing_ok=True)
                result, calls = self.publish(**environment)
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(all(x["method"] == "GET" for x in calls))
                if environment.get("EXISTING_RELEASE") == "later":
                    self.assertTrue(any(x["url"].endswith("page=2") for x in calls))

    def test_creation_and_upload_failures_leave_no_publish_or_overwrite_requests(self):
        for key in ["FAIL_CREATE", "BAD_CREATE", "FAIL_UPLOAD", "BAD_UPLOAD"]:
            with self.subTest(key=key):
                self.log.unlink(missing_ok=True)
                result, calls = self.publish(**{key: "true"})
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(all(x["method"] in {"GET", "POST"} for x in calls))
                creates = [
                    x for x in calls if x["method"] == "POST" and x["url"].endswith("/releases")
                ]
                self.assertEqual(len(creates), 1)
                self.assertTrue(creates[0]["data"]["draft"])

    def test_token_cleanup_on_success_mint_publish_and_revoke_failures(self):
        for environment in [
            {},
            {"MINT_FAILURE": "true"},
            {"FAIL_UPLOAD": "true"},
            {"REVOKE_FAILURE": "true"},
        ]:
            with self.subTest(environment=environment):
                self.log.unlink(missing_ok=True)
                self.sts_log.unlink(missing_ok=True)
                result, _ = self.publish(wrapper=True, **environment)
                self.assertEqual(result.returncode == 0, not environment, result.stderr)
                self.assertEqual(list(self.tokens.iterdir()), [])
                expected = ["token"] if "MINT_FAILURE" in environment else ["token", "revoke"]
                self.assertEqual(self.sts_log.read_text().splitlines(), expected)

    def test_wrapper_rejects_untrusted_triggers_before_minting(self):
        for environment in [
            {"CI_PIPELINE_SOURCE": "web"},
            {"CI_COMMIT_REF_PROTECTED": "false"},
            {"CI_PROJECT_PATH": "DataDog/other"},
            {"CI_COMMIT_TAG": "v0.1.0-rc.1"},
        ]:
            with self.subTest(environment=environment):
                result, calls = self.publish(wrapper=True, **environment)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(calls, [])
                self.assertFalse(self.sts_log.exists())
                self.assertEqual(list(self.tokens.iterdir()), [])

    def test_refuses_invalid_tag_commit_or_corrupt_artifact_before_requests(self):
        for environment in [{"CI_COMMIT_TAG": "v0.1.0-rc.1"}, {"CI_COMMIT_SHA": "c" * 40}]:
            with self.subTest(environment=environment):
                result, calls = self.publish(**environment)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(calls, [])
        self.archive.write_bytes(b"corrupted")
        result, calls = self.publish()
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(calls, [])


if __name__ == "__main__":
    unittest.main()
