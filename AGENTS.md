<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright 2026-Present Datadog, Inc. -->

# Agent instructions

## Git conventions

- Do not add coding-agent co-author trailers to commits.
- Do not add agent-generated promotional footers to PR descriptions.

## macOS sanitizer validation

- Use `-DDDC_SANITIZERS=undefined` for local sanitizer validation.
  See the macOS commands in [tests/sanitizers/README.md](tests/sanitizers/README.md).
- Use CI for ASan validation and Linux CI for leak checks.
- Use a fresh build directory when changing compilers or sanitizer configuration,
  and bound local CTest runs with `--timeout 60`.
