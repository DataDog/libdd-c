#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

set +x
set -euo pipefail

: "${GITHUB_TOKEN:?GITHUB_TOKEN is required}"
: "${CI_COMMIT_TAG:?CI_COMMIT_TAG is required}"
: "${CI_COMMIT_SHA:?CI_COMMIT_SHA is required}"

if [[ ! "$CI_COMMIT_TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] ||
   [[ ! "$CI_COMMIT_SHA" =~ ^[0-9a-f]{40}$ ]]; then
    echo "Expected a stable vX.Y.Z tag and its commit SHA." >&2
    exit 1
fi

cd "${1:?Source artifact directory is required}"
archive="libdd-c-${CI_COMMIT_TAG}-source.tar.gz"
jq -e --arg tag "$CI_COMMIT_TAG" --arg sha "$CI_COMMIT_SHA" --arg archive "$archive" \
    '.format == 1 and .tag == $tag and .commit == $sha and .archive == $archive' \
    release.json > /dev/null
expected="$(jq -er '.sha256' release.json)"
if [[ ! "$expected" =~ ^[0-9a-f]{64}$ ]] ||
   [[ "$(sha256sum "$archive")" != "$expected  $archive" ]] ||
   [[ "$(< SHA256SUMS)" != "$expected  $archive" ]]; then
    echo "Source archive checksum mismatch." >&2
    exit 1
fi

api() {
    curl --silent --show-error \
        --header @<(printf 'Authorization: Bearer %s\n' "$GITHUB_TOKEN") \
        --header 'Accept: application/vnd.github+json' \
        --header 'X-GitHub-Api-Version: 2022-11-28' "$@"
}

repository="https://api.github.com/repos/DataDog/libdd-c"
object="$(api --fail-with-body "$repository/git/ref/tags/$CI_COMMIT_TAG" | jq -e '.object')"
for ((depth = 0; depth < 16; depth++)); do
    type="$(jq -er '.type' <<< "$object")"
    sha="$(jq -er '.sha' <<< "$object")"
    if [[ ! "$sha" =~ ^[0-9a-f]{40}$ ]]; then
        echo "Invalid GitHub tag object." >&2
        exit 1
    fi
    if [[ "$type" == commit ]]; then
        break
    elif [[ "$type" == tag ]]; then
        object="$(api --fail-with-body "$repository/git/tags/$sha" | jq -e '.object')"
    else
        echo "GitHub tag does not resolve to a commit." >&2
        exit 1
    fi
done
if [[ "$type" != commit || "$sha" != "$CI_COMMIT_SHA" ]]; then
    echo "GitHub tag does not match the packaged commit." >&2
    exit 1
fi

page=1
while true; do
    releases="$(api --fail-with-body "$repository/releases?per_page=100&page=$page")"
    count="$(jq -er 'if type == "array" then length else error("Expected releases") end' <<< "$releases")"
    if jq -e --arg tag "$CI_COMMIT_TAG" 'any(.[]; .tag_name == $tag)' <<< "$releases" > /dev/null; then
        echo "A release already exists for this tag; refusing to overwrite it." >&2
        exit 1
    fi
    if ((count < 100)); then
        break
    fi
    ((page += 1))
done

payload="$(jq -n --arg tag "$CI_COMMIT_TAG" --arg sha "$CI_COMMIT_SHA" \
    --rawfile sums SHA256SUMS \
    '{tag_name: $tag, target_commitish: $sha, name: $tag, draft: true,
      prerelease: false, generate_release_notes: true,
      body: ("Source-only release.\n\n## SHA256\n```\n" + $sums + "```") }')"
release="$(api --fail-with-body --request POST "$repository/releases" \
    --header 'Content-Type: application/json' --data-binary "$payload")"
id="$(jq -er '.id | numbers' <<< "$release")"
if [[ ! "$id" =~ ^[0-9]+$ ]] || [[ "$(jq -r '.draft' <<< "$release")" != true ]]; then
    echo "GitHub did not return a draft release." >&2
    exit 1
fi

for asset in "$archive" SHA256SUMS; do
    uploaded="$(api --fail-with-body --request POST \
        "https://uploads.github.com/repos/DataDog/libdd-c/releases/$id/assets?name=$asset" \
        --header 'Content-Type: application/octet-stream' --data-binary "@$asset")"
    jq -e --arg name "$asset" '.state == "uploaded" and .name == $name' \
        <<< "$uploaded" > /dev/null
done
jq -r '"Created draft release: " + .html_url' <<< "$release"
