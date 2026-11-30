#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

set -euo pipefail
method=GET
data=
url=
while (($#)); do
    case "$1" in
        --request) method="$2"; shift ;;
        --data|--data-binary) data="$2"; shift ;;
        https://*) url="$1" ;;
    esac
    shift
done
jq -cn --arg method "$method" --arg url "$url" --arg data "$data" \
    '{method:$method,url:$url,data:(if $data == "" then null else (try ($data|fromjson) catch $data) end)}' \
    >> "$CURL_LOG"
case "$url" in
    */git/ref/tags/*)
        [[ "${MISSING_TAG:-}" != true ]] || exit 22
        type=commit
        sha="${REMOTE_COMMIT:-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa}"
        if [[ -n "${ANNOTATED_TAG:-}" ]]; then
            type=tag
            sha=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
        fi
        jq -cn --arg type "$type" --arg sha "$sha" '{object:{type:$type,sha:$sha}}'
        ;;
    */git/tags/*)
        jq -cn --arg sha "${REMOTE_COMMIT:-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa}" \
            '{object:{type:"commit",sha:$sha}}'
        ;;
    */releases\?*)
        [[ "${RELEASE_STATUS:-200}" == 200 ]] || exit 22
        if [[ "${EXISTING_RELEASE:-}" == later && "$url" == *page=1 ]]; then
            jq -cn '[range(0;100)|{tag_name:("v9.0."+tostring),draft:false}]'
        elif [[ -n "${EXISTING_RELEASE:-}" ]]; then
            jq -cn --arg existing "$EXISTING_RELEASE" \
                '[{tag_name:"v0.1.0",draft:($existing != "published")}]'
        else
            printf '[]\n'
        fi
        ;;
    */releases)
        [[ "$method" == POST && -z "${FAIL_CREATE:-}" ]] || exit 22
        if [[ -n "${BAD_CREATE:-}" ]]; then
            printf '{"unexpected":true}\n'
        else
            printf '{"id":7,"draft":true,"html_url":"https://example.invalid/release"}\n'
        fi
        ;;
    */assets\?name=*)
        [[ "$method" == POST && -z "${FAIL_UPLOAD:-}" ]] || exit 22
        state=uploaded
        [[ -z "${BAD_UPLOAD:-}" ]] || state=open
        jq -cn --arg name "${url##*\?name=}" --arg state "$state" \
            '{id:9,name:$name,state:$state}'
        ;;
    *) echo "Unexpected fake curl request: $method $url" >&2; exit 2 ;;
esac
