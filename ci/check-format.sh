#!/usr/bin/env bash
# Unless explicitly stated otherwise all files in this repository are licensed under the Apache License, Version 2.0.
# This product includes software developed at Datadog (https://www.datadoghq.com/). Copyright 2026-Present Datadog, Inc.

set -euo pipefail
cd "$(dirname "$0")/.."

case "${1:-}" in
  "")
    image=$(awk '/^  CI_IMAGE:/ { gsub(/"/, "", $2); print $2; exit }' .gitlab-ci.yml)
    git_dir=$(git rev-parse --path-format=absolute --git-common-dir)
    exec docker run --rm --platform linux/amd64 \
      --user "$(id -u):$(id -g)" --volume "$PWD:/src:ro" --workdir /src \
      --volume "$git_dir:$git_dir:ro" \
      "${image:?CI_IMAGE is missing}" bash ci/check-format.sh --native
    ;;
  --native) ;;
  *) echo "Usage: $0 [--native]" >&2; exit 2 ;;
esac

llvm_version=$(awk '/^  LLVM_VERSION:/ { gsub(/"/, "", $2); print $2; exit }' .gitlab-ci.yml)
test "$(clang -dumpversion)" = "${llvm_version:?LLVM_VERSION is missing}"
clang-format --version
clang-format --dump-config --assume-filename=check.c > /dev/null
clang-tidy --verify-config
git -c safe.directory="$PWD" ls-files -z -- '*.c' '*.h' \
  | xargs -0 -r clang-format --dry-run --Werror
