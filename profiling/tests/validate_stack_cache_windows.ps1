# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
param(
    [Parameter(Mandatory = $true)][string]$Artifacts,
    [Parameter(Mandatory = $true)][string]$DecoderSource
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
. (Join-Path $root "ci\setup-windows.ps1")

function Invoke-Checked {
    param([string]$File, [string[]]$Arguments)
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$File failed with exit code $LASTEXITCODE" }
}

if (-not (Test-Path (Join-Path $DecoderSource "build\cmake\CMakeLists.txt"))) {
    throw "An existing independent Zstd source tree is required: $DecoderSource"
}
New-Item -ItemType Directory -Path $Artifacts -Force | Out-Null
$build = Join-Path $root "build-stack-cache-validation"
$consumer = Join-Path $root "build-stack-cache-consumers"
try {
    Invoke-Checked "cmake.exe" @("-S", $root, "-B", $build,
        "-G", "Visual Studio 17 2022", "-A", "x64",
        "-DCMAKE_C_STANDARD=11", "-DCMAKE_C_EXTENSIONS=OFF",
        "-DCMAKE_CXX_STANDARD=11", "-DCMAKE_CXX_EXTENSIONS=OFF",
        "-DDDC_PROFILING_BUILD_TESTS=ON", "-DDDC_PROFILING_BUILD_EXAMPLES=ON",
        "-DDDC_PROFILING_BUILD_BENCHMARKS=ON", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
        "-DFETCHCONTENT_SOURCE_DIR_DDC_TEST_ZSTD=$DecoderSource")
    Invoke-Checked "cmake.exe" @("--build", $build, "--config", "Release", "--parallel", "4")
    Invoke-Checked "ctest.exe" @("--test-dir", $build, "-C", "Release", "--output-on-failure")
    Invoke-Checked (Join-Path $build "profiling\Release\ddc_profiling_test_normal.exe") @((Join-Path $Artifacts "semantic.pprof.zst"))

    $compilerFile = Get-ChildItem "$build\CMakeFiles\*\CMakeCCompiler.cmake" | Select-Object -First 1
    if (-not $compilerFile) { throw "Configured C compiler description not found" }
    $match = [regex]::Match((Get-Content $compilerFile.FullName -Raw), 'set\(CMAKE_C_COMPILER "([^"]+)"\)')
    if (-not $match.Success) { throw "Configured C compiler path not found" }
    $dumpbin = Join-Path (Split-Path $match.Groups[1].Value) "dumpbin.exe"
    if (-not (Test-Path $dumpbin)) { throw "dumpbin.exe not found next to cl.exe" }
    $pythonEntry = Select-String -LiteralPath (Join-Path $build "CMakeCache.txt") -Pattern '^_?Python3_EXECUTABLE:(?:FILEPATH|INTERNAL)=(.+)$' | Select-Object -First 1
    if (-not $pythonEntry) { throw "Python is required for the symbol and runner tests" }
    $python = $pythonEntry.Matches[0].Groups[1].Value
    $archive = Join-Path $build "profiling\Release\ddc_profiling.lib"
    $symbols = & $dumpbin /symbols $archive
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed with exit code $LASTEXITCODE" }
    $symbols | Set-Content -Encoding UTF8 (Join-Path $Artifacts "symbols.txt")
    Invoke-Checked $python @((Join-Path $PSScriptRoot "check_symbols.py"), $archive, "--dumpbin", $dumpbin)

    Invoke-Checked "cmake.exe" @("-S", (Join-Path $root "profiling\examples"), "-B", $consumer,
        "-G", "Visual Studio 17 2022", "-A", "x64", "-DDDC_SOURCE_DIR=$root",
        "-DCMAKE_C_STANDARD=11", "-DCMAKE_C_EXTENSIONS=OFF",
        "-DCMAKE_CXX_STANDARD=11", "-DCMAKE_CXX_EXTENSIONS=OFF")
    Invoke-Checked "cmake.exe" @("--build", $consumer, "--config", "Release", "--parallel", "4")
    Invoke-Checked (Join-Path $consumer "Release\ddc_profile_example_c.exe") @((Join-Path $Artifacts "consumer.pprof.zst"))
    Invoke-Checked (Join-Path $consumer "Release\ddc_profile_example_cpp.exe") @()

    $bench = Join-Path $build "profiling\Release\ddc_profiling_bench.exe"
    foreach ($mode in @("repeated", "deep", "unique", "labels", "recovery")) {
        $output = & $bench $mode 1000
        if ($LASTEXITCODE -ne 0) { throw "Benchmark smoke $mode failed: $LASTEXITCODE" }
        $output | Set-Content -Encoding UTF8 (Join-Path $Artifacts "$mode.csv")
    }
    Copy-Item $compilerFile.FullName (Join-Path $Artifacts "CMakeCCompiler.cmake")
    [ordered]@{
        status = "succeeded"
        source = $root
        build = $build
        consumerBuild = $consumer
        configuration = "Release"
        architecture = "x64"
        decoderSource = $DecoderSource
        maxStackDepth = 256
        performanceComparison = $false
        completedAt = (Get-Date).ToUniversalTime().ToString("o")
    } | ConvertTo-Json | Set-Content -Encoding UTF8 (Join-Path $Artifacts "validation-result.json")
    Write-Host "Windows stack-cache validation succeeded: $Artifacts"
}
finally {
    foreach ($directory in @($build, $consumer)) {
        if (Test-Path (Join-Path $directory "CMakeCache.txt")) {
            Copy-Item (Join-Path $directory "CMakeCache.txt") (Join-Path $Artifacts ((Split-Path $directory -Leaf) + "-CMakeCache.txt"))
        }
    }
    $testLog = Join-Path $build "Testing\Temporary\LastTest.log"
    if (Test-Path $testLog) { Copy-Item $testLog (Join-Path $Artifacts "LastTest.log") }
}
