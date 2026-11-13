# Unless explicitly stated otherwise all files in this repository are licensed under the Apache License, Version 2.0.
# This product includes software developed at Datadog (https://www.datadoghq.com/). Copyright 2026-Present Datadog, Inc.

$ErrorActionPreference = "Stop"

if (-not (Get-Command cmake.exe -ErrorAction SilentlyContinue)) {
    $cmakeBin = Join-Path $env:ProgramFiles "CMake\bin"
    if (-not (Test-Path (Join-Path $cmakeBin "cmake.exe"))) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
        if (-not (Test-Path $vswhere)) {
            throw "CMake is missing and vswhere.exe was not found."
        }
        $cmake = & $vswhere -latest -products "*" -version "[17.0,18.0)" `
            -requires Microsoft.VisualStudio.Component.VC.CMake.Project `
            -find "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
        if ($LASTEXITCODE -ne 0 -or -not $cmake) {
            throw "Visual Studio 2022 with C++ CMake tools is required."
        }
        $cmakeBin = Split-Path ($cmake | Select-Object -First 1)
    }
    $env:PATH = "$cmakeBin;$env:PATH"
}

cmake.exe --version
if ($LASTEXITCODE -ne 0) { throw "CMake could not run." }
Get-Command ctest.exe -ErrorAction Stop | Out-Null
