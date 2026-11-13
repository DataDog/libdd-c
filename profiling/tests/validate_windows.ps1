# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
param([string]$Baseline = "Z:\winshare\artifacts\libdd-c-baseline-86dd462e.git")
$ErrorActionPreference = "Stop"

function Invoke-Checked {
    param([string]$File, [string[]]$Arguments)
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$File failed with exit code $LASTEXITCODE"
    }
}

$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$stamp = Get-Date -Format "yyyyMMddTHHmmssfff"
$build = Join-Path $root "build-profiling-validation-$stamp"
$consumer = Join-Path $root "build-profiling-consumer-$stamp"
$artifacts = "Z:\winshare\artifacts\libdd-c-validation-$stamp"
New-Item -ItemType Directory -Path $artifacts -Force | Out-Null
Write-Host "Validation artifacts: $artifacts"

try {
    Invoke-Checked "cmake.exe" @("-S", $root, "-B", $build,
        "-G", "Visual Studio 17 2022", "-A", "x64",
        "-DDDC_PROFILING_BUILD_TESTS=ON", "-DDDC_PROFILING_BUILD_BENCHMARKS=ON",
        "-DDDC_PROFILING_BUILD_EXAMPLES=ON")
    Invoke-Checked "cmake.exe" @("--build", $build, "--config", "Release", "--parallel", "4")
    Invoke-Checked "ctest.exe" @("--test-dir", $build, "-C", "Release", "--output-on-failure")
    Invoke-Checked (Join-Path $build "profiling\Release\ddc_profiling_test_normal.exe") @((Join-Path $artifacts "semantic.pprof.zst"))

    $bench = Join-Path $build "profiling\Release\ddc_profiling_bench.exe"
    foreach ($mode in @("repeated", "unique", "deep", "labels", "recovery")) {
        $output = & $bench $mode 1000
        if ($LASTEXITCODE -ne 0) { throw "Benchmark $mode failed with exit code $LASTEXITCODE" }
        $output | Set-Content -Encoding UTF8 (Join-Path $artifacts "$mode.csv")
    }

    $compilerFile = Get-ChildItem "$build\CMakeFiles\*\CMakeCCompiler.cmake" | Select-Object -First 1
    if (-not $compilerFile) { throw "CMake compiler description not found" }
    $match = [regex]::Match((Get-Content $compilerFile.FullName -Raw), 'set\(CMAKE_C_COMPILER "([^"]+)"\)')
    if (-not $match.Success) { throw "Configured C compiler path not found" }
    $dumpbin = Join-Path (Split-Path $match.Groups[1].Value) "dumpbin.exe"
    $archive = Join-Path $build "profiling\Release\ddc_profiling.lib"
    $symbols = & $dumpbin /symbols $archive
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed with exit code $LASTEXITCODE" }
    $symbols | Set-Content -Encoding UTF8 (Join-Path $artifacts "symbols.txt")

    Invoke-Checked "cmake.exe" @("-S", (Join-Path $root "profiling\examples"), "-B", $consumer,
        "-G", "Visual Studio 17 2022", "-A", "x64", "-DDDC_SOURCE_DIR=$root")
    Invoke-Checked "cmake.exe" @("--build", $consumer, "--config", "Release", "--parallel", "4")
    Invoke-Checked (Join-Path $consumer "Release\ddc_profile_example_c.exe") @((Join-Path $artifacts "consumer.pprof.zst"))
    Invoke-Checked (Join-Path $consumer "Release\ddc_profile_example_cpp.exe") @()
    Copy-Item $compilerFile.FullName (Join-Path $artifacts "CMakeCCompiler.cmake")

    if (Test-Path $Baseline) {
        $pythonEntry = Select-String -LiteralPath (Join-Path $build "CMakeCache.txt") -Pattern '^_?Python3_EXECUTABLE:(?:FILEPATH|INTERNAL)=(.+)$' | Select-Object -First 1
        if (-not $pythonEntry) { throw "Python required for paired comparison" }
        $python = $pythonEntry.Matches[0].Groups[1].Value
        $source = Join-Path $build "baseline"
        Invoke-Checked "git.exe" @("clone", "--no-local", $Baseline, $source)
        Invoke-Checked $python @("-B", (Join-Path $PSScriptRoot "compare_extraction.py"),
            "--source", $source, "--build-dir", (Join-Path $build "comparison"),
            "--output", (Join-Path $artifacts "comparison.csv"),
            "--samples", "1000", "--repetitions", "1", "--cc", "cl", "--cxx", "cl",
            "--cmake-arg=-G", "--cmake-arg=Visual Studio 17 2022", "--cmake-arg=-A", "--cmake-arg=x64")
    }
    else {
        Write-Host "Paired comparison skipped: stage the pinned baseline at $Baseline"
    }
    Write-Host "Windows x64 Release validation succeeded: $artifacts"
}
finally {
    foreach ($directory in @($build, $consumer)) {
        if (Test-Path (Join-Path $directory "CMakeCache.txt")) {
            Copy-Item (Join-Path $directory "CMakeCache.txt") (Join-Path $artifacts ((Split-Path $directory -Leaf) + "-CMakeCache.txt"))
        }
    }
    $testLog = Join-Path $build "Testing\Temporary\LastTest.log"
    if (Test-Path $testLog) { Copy-Item $testLog (Join-Path $artifacts "LastTest.log") }
}
