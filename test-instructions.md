# PROF-16455 encoded-stack validation

Run from this worktree. Baseline is
`7c3bd7ce1301f5cb1ff108d9715d6f32d2f7c1be`.
These commands use locally installed LLVM 20.1.8 and an independent system Zstd
decoder (`pkg-config libzstd >= 1.5.5`). No profiler or remote campaign is required.

## Normal C11/C++11 tests and consumers (macOS)

```sh
export LLVM=/opt/homebrew/opt/llvm@20/bin
export BUILD=/tmp/libdd-c-stack-cache/candidate
cmake -S . -B "$BUILD" \
  -G 'Unix Makefiles' \
  -DCMAKE_AR=/usr/bin/ar -DCMAKE_RANLIB=/usr/bin/ranlib \
  -DCMAKE_C_COMPILER="$LLVM/clang" -DCMAKE_CXX_COMPILER="$LLVM/clang++" \
  -DCMAKE_C_STANDARD=11 -DCMAKE_C_EXTENSIONS=OFF \
  -DCMAKE_CXX_STANDARD=11 -DCMAKE_CXX_EXTENSIONS=OFF \
  -DCMAKE_BUILD_TYPE=Release \
  '-DCMAKE_C_FLAGS_RELEASE=-O3 -g -DNDEBUG' \
  '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -g -DNDEBUG' \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DDDC_PROFILING_BUILD_TESTS=ON \
  -DDDC_PROFILING_BUILD_EXAMPLES=ON \
  -DDDC_PROFILING_BUILD_BENCHMARKS=ON
cmake --build "$BUILD" --parallel 4
ctest --test-dir "$BUILD" --output-on-failure
"$LLVM/clang-format" --dry-run --Werror \
  profiling/src/profile_aggregation.c profiling/include/ddc/profiling.h \
  profiling/tests/test.c profiling/tests/stack_encoding.c \
  profiling/tests/bench_stacks.cpp
"$LLVM/clang-tidy" profiling/src/profile_aggregation.c -p "$BUILD" \
  '--warnings-as-errors=*' \
  --extra-arg=-isysroot --extra-arg="$(xcrun --show-sdk-path)"
```

Expected: eight CTests, including forced collisions, symbol checking, the
white-box encoding/growth test and consumers. The old 16,384-frame test is adapted
to 100 records of 256 frames, so total streamed payload still exceeds staging
capacity while respecting the new public limit. Limit tests cover 256, 257 and
`SIZE_MAX`, unchanged output IDs and allocation counts.

## UBSan

```sh
cmake -S . -B /tmp/libdd-c-stack-cache/ubsan \
  -G 'Unix Makefiles' \
  -DCMAKE_AR=/usr/bin/ar -DCMAKE_RANLIB=/usr/bin/ranlib \
  -DCMAKE_C_COMPILER="$LLVM/clang" -DCMAKE_CXX_COMPILER="$LLVM/clang++" \
  -DCMAKE_C_STANDARD=11 -DCMAKE_C_EXTENSIONS=OFF \
  -DCMAKE_CXX_STANDARD=11 -DCMAKE_CXX_EXTENSIONS=OFF \
  -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_C_FLAGS=-fsanitize=undefined -fno-sanitize-recover=all' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=undefined -fno-sanitize-recover=all' \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=undefined \
  -DDDC_PROFILING_BUILD_TESTS=ON -DDDC_PROFILING_BUILD_EXAMPLES=ON
cmake --build /tmp/libdd-c-stack-cache/ubsan --parallel 4
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ctest --test-dir /tmp/libdd-c-stack-cache/ubsan --output-on-failure
```

Expected: seven CTests; symbol inventory is deliberately skipped for sanitizer
builds. ASan+UBSan is blocked locally: an empty program times out with both LLVM
20 and Apple Clang. Probe commands/options/outcomes are retained in
`profiling/docs/measurements/encoded-stacks/validation.json`. No remote sanitizer
run was performed for this patch.

## Paired local measurements and independent decode

Use an existing environment with `profiling/tests/requirements.txt` installed.
The measured environment was `/tmp/libdd-c-decoder-venv/bin/python`:
protobuf 6.33.0, grpcio-tools 1.76.0, python-zstandard 0.25.0 / upstream Zstd 1.5.7.
The benchmark runner itself only needs Python's standard library. Decoder
packages are optional validation tools, not production dependencies.

```sh
mkdir -p /tmp/libdd-c-stack-baseline-repro
git archive 7c3bd7ce1301f5cb1ff108d9715d6f32d2f7c1be |
  tar -x -C /tmp/libdd-c-stack-baseline-repro
/tmp/libdd-c-decoder-venv/bin/python profiling/tests/compare_stacks.py \
  --baseline /tmp/libdd-c-stack-baseline-repro \
  --build-dir /tmp/libdd-c-stack-repro-build \
  --output-dir /tmp/libdd-c-stack-repro-results \
  --cc "$LLVM/clang" --cxx "$LLVM/clang++" \
  --repetitions 9 --samples 100000 --max-stack-depth 256 \
  --decoder-python /tmp/libdd-c-decoder-venv/bin/python \
  --validation-samples 100000
```

Use a fresh output directory: the runner refuses to overwrite raw results.
It builds the same `bench_stacks.cpp` against both sources, emits 252 raw rows,
records input/driver/binary hashes and compiler identity, and independently checks
20 paired full-size profiles. Fixture generation/file I/O is separate from the
nine measured trials. To request small validation fixtures instead, omit
`--validation-samples` (default 256 records).

The measured dataset initially generated the small fixtures, then generated
full-size fixtures from the same measured binaries. Both sets are recorded in
`profiling/docs/measurements/encoded-stacks/capped/`. Decoder checks include actual
compressed/raw protobuf byte equality, all sample references, frame order,
values, aggregation, timestamps and repeated exports. The original semantic
fixture can also be emitted by `ddc_profiling_test_normal <path>` in each build,
then checked with `profiling/tests/validate_fixture.py <baseline> <candidate>`.

The earlier unrestricted candidate can be reconstructed by applying
`profiling/docs/measurements/encoded-stacks/full-cache/candidate.patch` to another
clean baseline snapshot. Reuse this driver/runner with `--max-stack-depth 4096` to
reproduce its 324-row matrix. That patch reconstructs production/CMake inputs for
benchmarking, not the later capped tests. Do not run its >256-frame cases against
the final capped library.

## Windows worker validation

The registered `libdd-c` mapping still points to the original checkout. To test
this isolated worktree without changing that mapping, stage an immutable ZIP and
SHA-256 manifest under `winshare/artifacts`, then use a temporary project-local
worker entry script to extract and verify it in a fresh `C:\Repos` directory.
The worker's normal sync delivers only that temporary entry script; all candidate
builds/tests run against the verified snapshot, never from the SMB share.

The snapshot includes `profiling/tests/validate_stack_cache_windows.ps1`. Its
exact validation command is:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File `
  C:\Repos\libdd-c-stack-cache-20261116T082603Z\profiling\tests\validate_stack_cache_windows.ps1 `
  -Artifacts Z:\winshare\artifacts\libdd-c-stack-cache-20261116T082603Z `
  -DecoderSource C:\Repos\libdd-c\build-profiling-validation-20261113T135725815\_deps\ddc_test_zstd-src
```

That script bootstraps existing CMake/VS tools, configures explicit C11 with the
Visual Studio 2022 x64 generator, builds Release tests/examples/benchmarks, runs
CTest, exports the semantic fixture, explicitly audits COFF symbols and builds
standalone C/C++ consumers. Five 1,000-input benchmark workloads are smoke tests,
not a Windows performance comparison. An existing independent decoder source is
reused with `FETCHCONTENT_FULLY_DISCONNECTED=ON`; no download is needed.

Submit the staged entry script once through `winshare/worker/submit-job.sh` with
`libdd-c run-script --script <entry-script> --wait --timeout 600`. A wait timeout
does not cancel the job: resume its existing ID rather than submitting again.
Retain result/log/artifacts, independently decode the exported fixture on macOS,
and remove only the owned temporary entry script after completion.

Validated by job `20261116T082749Z-run-script-libdd-c-8d814c25`: succeeded,
exit 0, 42.208 seconds, MSVC 19.44.35230.0 / VS 2022 / CMake 4.5.0-rc1.
All eight CTests, the explicit symbol audit, standalone consumers and five smoke
cases passed. Independent generated-protobuf/upstream-Zstd decoding confirms
the Windows semantic fixture matches the Mac baseline/candidate byte-for-byte.

The result, snapshot manifest, test log, fixture, independent-decode output and
compiler description are retained under
`profiling/docs/measurements/encoded-stacks/windows/`. Full build/artifact data
remain at `win-sync/winshare/artifacts/libdd-c-stack-cache-20261116T082603Z` and
`C:\Repos\libdd-c-stack-cache-20261116T082603Z`. The temporary entry script was
removed from the original Mac checkout after completion; its executed contents
are retained with the share artifacts. Worker mappings were not changed.
The extraction PR was not changed by this validation.
