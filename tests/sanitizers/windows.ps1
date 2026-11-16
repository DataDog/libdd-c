# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
param(
    [string]$BuildDirectory,
    [string]$PythonExecutable
)

$ErrorActionPreference = 'Stop'

function Initialize-CMake {
    if (Get-Command cmake.exe -ErrorAction SilentlyContinue) {
        return
    }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $cmakePaths = & $vswhere -latest -products '*' -version '[17.0,18.0)' `
        -requires Microsoft.VisualStudio.Component.VC.CMake.Project `
        -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    $cmakeExecutable = $cmakePaths | Select-Object -First 1
    if (-not $cmakeExecutable) {
        throw 'Install CMake or the Visual Studio 2022 C++ CMake tools.'
    }

    $cmakeDirectory = Split-Path $cmakeExecutable
    $env:PATH = "$cmakeDirectory;$env:PATH"
}

function Invoke-SanitizerConfigure {
    param(
        [string]$SourceDirectory,
        [string]$BuildDirectory,
        [string]$PythonExecutable
    )

    $configureArguments = @(
        '-S', $SourceDirectory,
        '-B', $BuildDirectory,
        '-G', 'Visual Studio 17 2022',
        '-A', 'x64',
        '-DDDC_SANITIZERS=address'
    )
    if ($PythonExecutable) {
        $configureArguments += "-DPython3_EXECUTABLE=$PythonExecutable"
    }
    cmake.exe @configureArguments
    if ($LASTEXITCODE -ne 0) {
        throw 'Windows ASan configuration failed.'
    }
}

function Invoke-SanitizerBuild {
    param([string]$BuildDirectory)

    cmake.exe --build $BuildDirectory --config RelWithDebInfo --parallel 4 --verbose
    if ($LASTEXITCODE -ne 0) {
        throw 'Windows ASan build failed.'
    }
}

function Invoke-SanitizerTests {
    param([string]$BuildDirectory)

    ctest.exe --test-dir $BuildDirectory -C RelWithDebInfo --output-on-failure --no-tests=error
    if ($LASTEXITCODE -ne 0) {
        throw 'Windows ASan smoke test failed.'
    }
}

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $BuildDirectory) {
    $BuildDirectory = Join-Path $repositoryRoot '.sanitizers\windows'
}

Initialize-CMake
Invoke-SanitizerConfigure -SourceDirectory $PSScriptRoot `
    -BuildDirectory $BuildDirectory -PythonExecutable $PythonExecutable
Invoke-SanitizerBuild -BuildDirectory $BuildDirectory
Invoke-SanitizerTests -BuildDirectory $BuildDirectory
