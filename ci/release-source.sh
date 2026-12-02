#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

set +x
set -euo pipefail

if [[ "${CI_PIPELINE_SOURCE:-}" != push || "${CI_PROJECT_PATH:-}" != DataDog/libdd-c ||
      "${CI_COMMIT_REF_PROTECTED:-false}" != true ]] ||
   [[ ! "${CI_COMMIT_TAG:-}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Source releases require a protected vX.Y.Z tag push in DataDog/libdd-c (got source='${CI_PIPELINE_SOURCE:-}', project='${CI_PROJECT_PATH:-}', protected='${CI_COMMIT_REF_PROTECTED:-false}', tag='${CI_COMMIT_TAG:-}')." >&2
    exit 1
fi

umask 077
token_file="$(mktemp)"
cleanup() {
    status=$?
    if [[ -s "$token_file" ]]; then
        dd-octo-sts revoke -t "$(<"$token_file")" || status=1
    fi
    rm -f "$token_file"
    exit "$status"
}
trap cleanup EXIT
dd-octo-sts token --scope DataDog --policy libdd-c.gitlab.release.tags > "$token_file"
GITHUB_TOKEN="$(<"$token_file")"
export GITHUB_TOKEN
bash ci/publish-source-release.sh "${1:?Source artifact directory is required}"
