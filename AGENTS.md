<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright 2026-Present Datadog, Inc. -->

# Agent instructions

## macOS sanitizer validation

- Use `/usr/bin/clang`, `/usr/bin/clang++` and `-DDDC_SANITIZERS=undefined`.
  See the macOS commands in [tests/sanitizers/README.md](tests/sanitizers/README.md).
- Run ASan and leak checks in the pinned Linux CI image, not natively on macOS.
- Use a fresh build directory when changing compilers or sanitizer configuration,
  and bound local CTest runs with `--timeout 60`.
