# Unless explicitly stated otherwise all files in this repository are licensed under the Apache License, Version 2.0.
# This product includes software developed at Datadog (https://www.datadoghq.com/). Copyright 2026-Present Datadog, Inc.

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "setup-windows.ps1")

$python = & uv python find --offline cpython-3.12-windows-x86_64
if ($LASTEXITCODE -ne 0 -or -not $python) { throw "Preinstalled x64 Python 3.12 was not found." }

cmake.exe -S C:\workspace -B C:\build -G "Visual Studio 17 2022" -A x64 `
    -DDDC_PROFILING_BUILD_TESTS=ON -DDDC_PROFILING_BUILD_EXAMPLES=ON `
    -DDDC_PROFILING_BUILD_BENCHMARKS=ON "-DPython3_EXECUTABLE=$python"
if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed." }

cmake.exe --build C:\build --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { throw "Windows build failed." }

ctest.exe --test-dir C:\build -C Release --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "Windows tests failed." }
