<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright 2026-Present Datadog, Inc. -->

# Sanitizer smoke test

Standalone C/C++ checks for ASan heap errors, UBSan signed overflow and Linux
leak detection. This checks sanitizer runtimes, not libdd-c library code.

| Configuration | Coverage |
| --- | --- |
| Linux x64/glibc, LLVM/compiler-rt 20.1.8 | ASan, UBSan and leak detection; child CI pipeline |
| macOS arm64, Apple Clang 17, SDK 26.2 | UBSan tested locally; ASan blocked by a runtime hang before main |
| Windows x64, MSVC 19.44, SDK 10.0.26100.0 | ASan tested locally; child CI pipeline; no UBSan or leak detection |

## Run locally

Requires CMake, Python 3 and a C/C++ compiler. Use a fresh build directory when
changing toolchains.

```sh
# Linux, inside the existing pinned CI image:
cmake -S tests/sanitizers -B /tmp/ddc-sanitizers \
  -DCMAKE_C_COMPILER=/opt/llvm/bin/clang -DCMAKE_CXX_COMPILER=/opt/llvm/bin/clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DDDC_SANITIZERS=address,undefined
cmake --build /tmp/ddc-sanitizers --verbose
ctest --test-dir /tmp/ddc-sanitizers --output-on-failure --no-tests=error

# macOS arm64, using Xcode's UBSan runtime:
cmake -S tests/sanitizers -B /tmp/ddc-ubsan \
  -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DDDC_SANITIZERS=undefined
cmake --build /tmp/ddc-ubsan --verbose
ctest --test-dir /tmp/ddc-ubsan --output-on-failure --no-tests=error
```

On Windows, install Visual Studio 2022 C++ tools with AddressSanitizer, CMake and
Python 3, then run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\sanitizers\windows.ps1
```
