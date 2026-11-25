#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.

set -eu
printf '%s\n' "$1" >> "$STS_LOG"
case "$1" in
    token)
        [[ "$*" == 'token --scope DataDog --policy libdd-c.gitlab.release.tags' ]]
        [[ "${MINT_FAILURE:-}" != true ]] || exit 9
        printf 'test-only'
        ;;
    revoke)
        [[ "$*" == 'revoke -t test-only' ]]
        [[ "${REVOKE_FAILURE:-}" != true ]] || exit 8
        ;;
    *) exit 2 ;;
esac
