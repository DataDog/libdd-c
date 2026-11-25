# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

"""Offline curl replacement for the release publisher tests."""

import json
import os
import sys
from pathlib import Path

args = sys.argv[1:]
url = next(x for x in args if x.startswith("https://"))
method = args[args.index("--request") + 1] if "--request" in args else "GET"
record = {"method": method, "url": url}
if "--data-binary" in args:
    data = args[args.index("--data-binary") + 1]
    record["data"] = data if data.startswith("@") else json.loads(data)
with Path(os.environ["CURL_LOG"]).open("a") as log:
    log.write(json.dumps(record) + "\n")

commit = os.environ.get("REMOTE_COMMIT", "a" * 40)
if "/git/ref/tags/" in url:
    if os.environ.get("MISSING_TAG"):
        sys.exit(22)
    result = {"object": {"type": "commit", "sha": commit}}
    if os.environ.get("ANNOTATED_TAG"):
        result = {"object": {"type": "tag", "sha": "b" * 40}}
elif "/git/tags/" in url:
    result = {"object": {"type": "commit", "sha": commit}}
elif "/releases?" in url:
    if os.environ.get("RELEASE_STATUS", "200") != "200":
        sys.exit(22)
    existing = os.environ.get("EXISTING_RELEASE")
    result = [] if not existing else [{"tag_name": "v0.1.0", "draft": existing == "draft"}]
    if existing == "later" and url.endswith("page=1"):
        result = [{"tag_name": f"v9.0.{i}", "draft": False} for i in range(100)]
elif method == "POST" and url.endswith("/releases"):
    if os.environ.get("FAIL_CREATE"):
        sys.exit(22)
    result = {"id": 7, "draft": True, "html_url": "https://example.invalid/release"}
    if os.environ.get("BAD_CREATE"):
        result = {"unexpected": True}
elif method == "POST" and "/assets?name=" in url:
    if os.environ.get("FAIL_UPLOAD"):
        sys.exit(22)
    result = {"id": 9, "state": "uploaded", "name": url.split("?name=", 1)[1]}
    if os.environ.get("BAD_UPLOAD"):
        result["state"] = "open"
else:
    raise SystemExit("Unexpected test request: " + url)
print(json.dumps(result))
