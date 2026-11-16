# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
param([string]$BuildDirectory, [string]$PythonExecutable)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $BuildDirectory) { $BuildDirectory = Join-Path $root '.sanitizers\windows' }

if (-not (Get-Command cmake.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $cmake = & $vswhere -latest -products '*' -version '[17.0,18.0)' `
        -requires Microsoft.VisualStudio.Component.VC.CMake.Project `
        -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (-not $cmake) { throw 'Install CMake or the Visual Studio 2022 C++ CMake tools.' }
    $env:PATH = "$(Split-Path ($cmake | Select-Object -First 1));$env:PATH"
}
$pythonOptions = @()
if ($PythonExecutable) { $pythonOptions = @("-DPython3_EXECUTABLE=$PythonExecutable") }
cmake.exe -S $PSScriptRoot -B $BuildDirectory -G 'Visual Studio 17 2022' -A x64 `
    -DDDC_SANITIZERS=address @pythonOptions
if ($LASTEXITCODE -ne 0) { throw 'Windows ASan configuration failed.' }
cmake.exe --build $BuildDirectory --config RelWithDebInfo --parallel 4 --verbose
if ($LASTEXITCODE -ne 0) { throw 'Windows ASan build failed.' }
ctest.exe --test-dir $BuildDirectory -C RelWithDebInfo --output-on-failure --no-tests=error
if ($LASTEXITCODE -ne 0) { throw 'Windows ASan smoke test failed.' }
