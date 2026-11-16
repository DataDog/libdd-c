# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
$ErrorActionPreference = "Stop"
$artifacts = "Z:\winshare\artifacts\libdd-c-essential-c7c8a85"
$root = "C:\Repos\libdd-c-essential-c7c8a85"
$archive = Join-Path $artifacts "candidate.zip"
$expected = "7d3af4d1f0e978cfdfaf22242d3cfe33a7b9030ca9d5101a9739630c7a87eac7"
if ((Get-FileHash $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { throw "Archive hash mismatch" }
if (Test-Path $root) { throw "Refusing to overwrite $root" }
Expand-Archive -LiteralPath $archive -DestinationPath $root
$manifest = Get-Content (Join-Path $artifacts "snapshot.json") -Raw | ConvertFrom-Json
foreach ($file in $manifest.files.PSObject.Properties) {
    if ((Get-FileHash (Join-Path $root $file.Name) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $file.Value) { throw "Member hash mismatch: $($file.Name)" }
}
Write-Host "Verified $(@($manifest.files.PSObject.Properties).Count) snapshot files."
. (Join-Path $root "ci\setup-windows.ps1")
$decoder = "C:\Repos\libdd-c\build-profiling-validation-20261113T135725815\_deps\ddc_test_zstd-src"
if (-not (Test-Path (Join-Path $decoder "build\cmake\CMakeLists.txt"))) { throw "Offline decoder source missing" }
$build = Join-Path $root "build-regressions"
try {
    cmake.exe -S $root -B $build -G "Visual Studio 17 2022" -A x64 `
        -DCMAKE_C_STANDARD=11 -DCMAKE_C_EXTENSIONS=OFF -DCMAKE_CXX_STANDARD=11 -DCMAKE_CXX_EXTENSIONS=OFF `
        -DDDC_PROFILING_BUILD_TESTS=ON -DDDC_PROFILING_BUILD_EXAMPLES=ON `
        -DFETCHCONTENT_FULLY_DISCONNECTED=ON "-DFETCHCONTENT_SOURCE_DIR_DDC_TEST_ZSTD=$decoder"
    if ($LASTEXITCODE -ne 0) { throw "CMake failed" }
    cmake.exe --build $build --config Release --parallel 4
    if ($LASTEXITCODE -ne 0) { throw "Build failed" }
    ctest.exe --test-dir $build -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "CTest failed" }
    $listing = (& ctest.exe --test-dir $build -C Release --show-only=json-v1 | Out-String | ConvertFrom-Json)
    if ($LASTEXITCODE -ne 0 -or @($listing.tests).Count -ne 7) { throw "Expected seven regression tests" }
    & (Join-Path $build "profiling\Release\ddc_profiling_test_normal.exe") (Join-Path $artifacts "semantic.pprof.zst")
    if ($LASTEXITCODE -ne 0) { throw "Semantic fixture failed" }
    [ordered]@{status="succeeded";sourceCommit=$manifest.source_commit;tests=@($listing.tests.name);configuration="Release";architecture="x64";source=$root;decoderSource=$decoder;completedAt=(Get-Date).ToUniversalTime().ToString("o")} | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 (Join-Path $artifacts "validation-result.json")
    Write-Host "Post-cleanup Windows validation succeeded."
}
finally {
    $log = Join-Path $build "Testing\Temporary\LastTest.log"
    if (Test-Path $log) { Copy-Item $log (Join-Path $artifacts "LastTest.log") }
    if (Test-Path (Join-Path $build "CMakeCache.txt")) { Copy-Item (Join-Path $build "CMakeCache.txt") (Join-Path $artifacts "CMakeCache.txt") }
}
