#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

set -euo pipefail
cd "$(dirname "$0")/../.."
temporary="$(mktemp -d)"
trap 'rm -rf "$temporary"' EXIT
mkdir "$temporary/bin" "$temporary/artifacts" "$temporary/tokens"
cp tests/source_release/fake_curl.sh "$temporary/bin/curl"
cp tests/source_release/fake_sts.sh "$temporary/bin/dd-octo-sts"
chmod +x "$temporary/bin/curl" "$temporary/bin/dd-octo-sts"
export PATH="$temporary/bin:$PATH"
export GITHUB_TOKEN=test-only CI_COMMIT_SHA=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
export CI_COMMIT_TAG=v0.1.0 CI_PROJECT_PATH=DataDog/libdd-c CI_PIPELINE_SOURCE=push
export CI_COMMIT_REF_PROTECTED=true CURL_LOG="$temporary/curl.jsonl" STS_LOG="$temporary/sts.log"
export TMPDIR="$temporary/tokens"
archive=libdd-c-v0.1.0-source.tar.gz
printf 'test archive' > "$temporary/artifacts/$archive"
digest="$(sha256sum "$temporary/artifacts/$archive")"
digest="${digest%% *}"
printf '%s  %s\n' "$digest" "$archive" > "$temporary/artifacts/SHA256SUMS"
jq -n --arg tag "$CI_COMMIT_TAG" --arg commit "$CI_COMMIT_SHA" \
    --arg archive "$archive" --arg sha "$digest" \
    '{format:1,tag:$tag,commit:$commit,archive:$archive,sha256:$sha}' \
    > "$temporary/artifacts/release.json"

check() {
    if ! "$@"; then
        echo "Assertion failed: $*" >&2
        exit 1
    fi
}

run() {
    local script="$1"
    shift
    : > "$CURL_LOG"
    : > "$STS_LOG"
    if env REMOTE_COMMIT= RELEASE_STATUS=200 ANNOTATED_TAG= MISSING_TAG= EXISTING_RELEASE= \
        FAIL_CREATE= BAD_CREATE= FAIL_UPLOAD= BAD_UPLOAD= MINT_FAILURE= REVOKE_FAILURE= \
        "$@" bash -x "$script" "$temporary/artifacts" \
        > "$temporary/stdout" 2> "$temporary/stderr"; then
        status=0
    else
        status=$?
    fi
    local output
    output="$(<"$temporary/stdout")$(<"$temporary/stderr")"
    check test "${output/test-only/}" = "$output"
}

only_creates_drafts() {
    local annotated
    for annotated in '' true; do
        run ci/publish-source-release.sh "ANNOTATED_TAG=$annotated"
        check test "$status" = 0
        # shellcheck disable=SC2016
        check jq -es --arg tag "$CI_COMMIT_TAG" --arg commit "$CI_COMMIT_SHA" \
            --arg archive "@$archive" '
            map(select(.method == "POST")) as $p |
            all(.[]; .method == "GET" or .method == "POST") and
            ($p|length) == 3 and $p[0].data.tag_name == $tag and $p[0].data.draft == true and
            $p[0].data.prerelease == false and $p[0].data.target_commitish == $commit and
            $p[1].data == $archive and $p[2].data == "@SHA256SUMS"' "$CURL_LOG" > /dev/null
    done
}

refuses_wrong_or_missing_tags() {
    local setting
    for setting in REMOTE_COMMIT=cccccccccccccccccccccccccccccccccccccccc MISSING_TAG=true; do
        run ci/publish-source-release.sh "$setting"
        check test "$status" != 0
        check jq -es 'length > 0 and all(.[]; .method == "GET")' "$CURL_LOG" > /dev/null
    done
}

refuses_existing_releases_and_lookup_errors() {
    local setting
    for setting in EXISTING_RELEASE=draft EXISTING_RELEASE=published EXISTING_RELEASE=later \
        RELEASE_STATUS=403 RELEASE_STATUS=500; do
        run ci/publish-source-release.sh "$setting"
        check test "$status" != 0
        check jq -es 'all(.[]; .method == "GET")' "$CURL_LOG" > /dev/null
        if [[ "$setting" == EXISTING_RELEASE=later ]]; then
            check jq -es 'any(.[]; .url|endswith("page=2"))' "$CURL_LOG" > /dev/null
        fi
    done
}

fails_closed_on_creation_and_upload_errors() {
    local setting
    for setting in FAIL_CREATE=true BAD_CREATE=true FAIL_UPLOAD=true BAD_UPLOAD=true; do
        run ci/publish-source-release.sh "$setting"
        check test "$status" != 0
        # shellcheck disable=SC2016
        check jq -es '
            map(select(.method == "POST" and (.url|endswith("/releases")))) as $p |
            all(.[]; .method == "GET" or .method == "POST") and
            ($p|length) == 1 and $p[0].data.draft == true' "$CURL_LOG" > /dev/null
    done
}

token_cleanup_on_success_and_failures() {
    local setting minted revoked
    for setting in '' MINT_FAILURE=true FAIL_UPLOAD=true REVOKE_FAILURE=true; do
        if [[ -n "$setting" ]]; then
            run ci/release-source.sh "$setting"
            check test "$status" != 0
        else
            run ci/release-source.sh
            check test "$status" = 0
        fi
        check test -z "$(find "$TMPDIR" -mindepth 1 -print -quit)"
        minted="$(<"$STS_LOG")"
        revoked=$'token\nrevoke'
        [[ "$setting" != MINT_FAILURE=true ]] || revoked=token
        check test "$minted" = "$revoked"
    done
}

refuses_untrusted_triggers_before_minting() {
    local setting
    for setting in CI_PIPELINE_SOURCE=web CI_COMMIT_REF_PROTECTED=false \
        CI_PROJECT_PATH=DataDog/other CI_COMMIT_TAG=v0.1.0-rc.1 CI_COMMIT_TAG=; do
        run ci/release-source.sh "$setting"
        check test "$status" != 0
        check test ! -s "$CURL_LOG"
        check test ! -s "$STS_LOG"
        check test -z "$(find "$TMPDIR" -mindepth 1 -print -quit)"
    done
}

refuses_invalid_or_corrupt_inputs_before_requests() {
    local setting
    for setting in CI_COMMIT_TAG=v0.1.0-rc.1 CI_COMMIT_SHA=cccccccccccccccccccccccccccccccccccccccc; do
        run ci/publish-source-release.sh "$setting"
        check test "$status" != 0
        check test ! -s "$CURL_LOG"
    done
    printf 'corrupted' > "$temporary/artifacts/$archive"
    run ci/publish-source-release.sh
    check test "$status" != 0
    check test ! -s "$CURL_LOG"
}

passed=0
for group in only_creates_drafts refuses_wrong_or_missing_tags \
    refuses_existing_releases_and_lookup_errors fails_closed_on_creation_and_upload_errors \
    token_cleanup_on_success_and_failures refuses_untrusted_triggers_before_minting \
    refuses_invalid_or_corrupt_inputs_before_requests; do
    "$group"
    ((passed += 1))
    printf 'ok %s - %s\n' "$passed" "$group"
done
printf '%s publisher test groups passed\n' "$passed"
