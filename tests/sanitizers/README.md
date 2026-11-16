<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright 2026-Present Datadog, Inc. -->

# Sanitizer smoke test

A standalone CMake project that checks the sanitizer runtime independently of
libdd-c. Nothing here is built or linked by SDK consumers. Python 3 is needed
only to run the check.

```sh
# Linux, inside the existing pinned CI image (LLVM/compiler-rt 20.1.8):
cmake -S tests/sanitizers -B /tmp/ddc-sanitizers \
  -DCMAKE_C_COMPILER=/opt/llvm/bin/clang -DCMAKE_CXX_COMPILER=/opt/llvm/bin/clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DDDC_SANITIZERS=address,undefined
cmake --build /tmp/ddc-sanitizers --verbose
ctest --test-dir /tmp/ddc-sanitizers --output-on-failure --no-tests=error

# macOS arm64, validated with Xcode's UBSan runtime:
cmake -S tests/sanitizers -B /tmp/ddc-ubsan \
  -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DDDC_SANITIZERS=undefined
cmake --build /tmp/ddc-ubsan --verbose
ctest --test-dir /tmp/ddc-ubsan --output-on-failure --no-tests=error
```

Use a fresh build directory when changing toolchains. Selecting `address` runs
ASan alone; selecting `undefined` runs UBSan alone. Neither is silently skipped.

## Coverage

| Configuration | ASan | UBSan | LeakSanitizer |
| --- | --- | --- | --- |
| Linux x64/glibc 2.39, Ubuntu 24.04, pinned LLVM/compiler-rt 20.1.8 | Passed | Passed | Passed, enabled with ASan |
| macOS arm64 26.7.2 (25G332), Apple Clang 17.0.0 (clang-1700.6.4.2), SDK 26.2 | Unresolved runtime hang before main | Passed | Standalone `-fsanitize=leak` rejected as unsupported |
| Same macOS/SDK, Homebrew LLVM/compiler-rt 20.1.8 | Unresolved runtime hang before main | Not selected | Standalone runtime hangs during exit-time leak checking |
| Windows x64, MSVC | Validation deferred | Unsupported by MSVC | Unsupported |
| Windows x64, clang-cl | Installation/runtime not yet inspected | Requires matching compiler-rt; not validated | Unsupported |

Linux CI uses the existing image digest and toolchain unchanged. No suitable
macOS CI runner has been established for this repository: macOS currently has
local coverage only. Windows validation is deferred while the shared worker is
in use; no Windows sanitizer job is added. A broken runtime is not equivalent to
an unsupported sanitizer.

The check requires 20 successful clean C launches and 20 clean C++ launches.
Isolated negative controls must exit nonzero **and** emit the expected heap-error,
signed-overflow or Linux leak diagnostic. Volatile operations prevent removal of
the deliberate faults. A signal or timeout alone is failure, never detection.
There are no retries, suppressions or ASLR changes. Reports are fatal and Linux
leak detection is enabled.

Each control has a 60-second deadline. A timed-out macOS process is sampled before
being killed. Controls do not spawn children; cleanup targets only the launched
process. `results.json` retains identities, options, exit status and stdout/stderr.
Build logs/`compile_commands.json` retain flags. CI preserves diagnostics on
failure without publishing control binaries as SDK artifacts.

`cmake/Sanitizers.cmake` provides `ddc_instrument(target)` with PRIVATE compile and
runtime link options. `DDC_SANITIZERS` defaults to empty (disabled). Instrument both
static-library code and its executables explicitly; no runtime requirement is
propagated through public interfaces. Main has no library build targets yet, so
its CI job is named `sanitizer-runtime-linux`: real library test integration is a
separate change, including a separate plain-build symbol/ABI audit.
