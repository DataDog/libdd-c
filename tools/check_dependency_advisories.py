#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Check manifest pins against OSV and public upstream GitHub advisories."""

import argparse
import hashlib
import json
import re
import sys
import urllib.parse
import urllib.request
from pathlib import Path

MANIFEST = Path(__file__).resolve().parents[1] / "vendor/manifest.json"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def request_json(url, payload=None):
    headers = {"Accept": "application/json", "User-Agent": "libdd-c-advisory-check"}
    data = None
    if payload is not None:
        data = json.dumps(payload).encode()
        headers["Content-Type"] = "application/json"
    request = urllib.request.Request(url, data=data, headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            require(response.status == 200, f"Unexpected HTTP status: {response.status}")
            return json.load(response), 'rel="next"' in response.headers.get("Link", "")
    except Exception as error:
        raise ValueError(f"{url}: {error}") from error


def github_advisories(repository):
    advisories = []
    for page in range(1, 11):
        body, more = request_json(
            f"https://api.github.com/repos/{repository}/security-advisories"
            f"?per_page=100&page={page}"
        )
        require(isinstance(body, list), "Invalid GitHub advisory response")
        for advisory in body:
            require(isinstance(advisory, dict), "Invalid GitHub advisory record")
            require(
                all(
                    isinstance(advisory.get(key), str) and advisory[key]
                    for key in ("ghsa_id", "summary", "html_url", "updated_at")
                ),
                "Incomplete GitHub advisory record",
            )
            require(isinstance(advisory.get("vulnerabilities"), list), "Invalid affected versions")
            if not advisory.get("withdrawn_at"):
                advisories.append(advisory)
        if not more:
            return advisories
    raise ValueError("GitHub advisory response exceeds 10 pages; check is incomplete")


def review_context(manifest, build_file):
    context = {"files": manifest["files"], "build": build_file.read_text()}
    return hashlib.sha256(json.dumps(context, sort_keys=True).encode()).hexdigest()


def check(manifest, build_file):
    context = review_context(manifest, build_file)
    components = manifest["components"]
    require(isinstance(components, list) and components, "No manifest components")
    results = []
    names = set()
    for component in components:
        name, pin = component["name"], component["pin"]
        require(isinstance(name, str) and re.fullmatch(r"[\w.-]+", name), "Invalid component name")
        require(name not in names, f"Duplicate component: {name}")
        names.add(name)
        require(isinstance(pin, str) and pin, f"Missing pin: {name}")
        repository = component["repository"]
        require(
            isinstance(repository, str)
            and re.fullmatch(r"https://github\.com/[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository),
            f"Not a public GitHub repository URL: {name}",
        )
        repository = repository.removeprefix("https://github.com/")
        advisories = github_advisories(repository)
        commit = pin
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            body, _ = request_json(
                f"https://api.github.com/repos/{repository}/commits/{urllib.parse.quote(pin, safe='')}"
            )
            require(isinstance(body, dict), f"Invalid commit response: {name}")
            commit = body.get("sha", "")
        require(
            isinstance(commit, str) and re.fullmatch(r"[0-9a-f]{40}", commit),
            f"Invalid commit: {name}",
        )
        review = component.get("advisory_review", {})
        require(isinstance(review, dict), f"Invalid advisory review: {name}")
        reviewed = (
            review.get("github", {})
            if review.get("pin") == pin
            and review.get("commit") == commit
            and review.get("context_sha256") == context
            else {}
        )
        require(isinstance(reviewed, dict), f"Invalid GitHub reviews: {name}")
        github = []
        for advisory in advisories:
            record = reviewed.get(advisory["ghsa_id"], {})
            require(isinstance(record, dict), f"Invalid review: {advisory['ghsa_id']}")
            accepted = (
                record.get("updated_at") == advisory["updated_at"]
                and isinstance(record.get("reason"), str)
                and bool(record["reason"].strip())
            )
            github.append(
                {
                    "id": advisory["ghsa_id"],
                    "url": advisory["html_url"],
                    "summary": advisory["summary"],
                    "updated_at": advisory["updated_at"],
                    "affected": advisory["vulnerabilities"],
                    "reviewed": accepted,
                    "review_reason": record["reason"] if accepted else None,
                }
            )
        results.append(
            {
                "name": name,
                "version": component["version"],
                "pin": pin,
                "commit": commit,
                "review_context_sha256": context,
                "github": github,
                "osv": [],
            }
        )

    body, _ = request_json(
        "https://api.osv.dev/v1/querybatch",
        {"queries": [{"commit": component["commit"]} for component in results]},
    )
    require(isinstance(body, dict) and "error" not in body, "Invalid OSV response")
    matches = body.get("results")
    require(isinstance(matches, list) and len(matches) == len(results), "Incomplete OSV results")
    for component, match in zip(results, matches):
        require(
            isinstance(match, dict) and set(match) <= {"vulns", "next_page_token"},
            "Invalid OSV result fields",
        )
        require(not match.get("next_page_token"), "OSV response is paginated; check is incomplete")
        vulnerabilities = match.get("vulns", [])
        require(isinstance(vulnerabilities, list), "Invalid OSV vulnerabilities")
        for vulnerability in vulnerabilities:
            require(
                isinstance(vulnerability, dict)
                and isinstance(vulnerability.get("id"), str)
                and vulnerability["id"],
                "Invalid OSV advisory",
            )
        component["osv"] = vulnerabilities
    return results


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=MANIFEST)
    parser.add_argument("--output", type=Path)
    parser.add_argument(
        "--allow-findings",
        action="store_true",
        help="Return success for advisory findings; incomplete checks still fail.",
    )
    args = parser.parse_args(argv)
    try:
        components = check(
            json.loads(args.manifest.read_text()), args.manifest.with_name("CMakeLists.txt")
        )
        findings = any(
            component["osv"] or any(not advisory["reviewed"] for advisory in component["github"])
            for component in components
        )
        report = {
            "status": "review_required" if findings else "no_unreviewed_advisories",
            "components": components,
        }
        if findings and args.allow_findings:
            print(
                "WARNING: dependency advisories require review; see the JSON report.",
                file=sys.stderr,
            )
        status = 1 if findings and not args.allow_findings else 0
    except Exception as error:
        report = {"status": "error", "error": str(error)}
        status = 2
    text = json.dumps(report, indent=2) + "\n"
    print(text, end="")
    if args.output:
        try:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(text)
        except OSError as error:
            print(f"Cannot write report: {error}", file=sys.stderr)
            return 2
    return status


if __name__ == "__main__":
    sys.exit(main())
