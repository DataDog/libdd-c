# PROF-16455 extraction report

## Scope and result

Extracted dd-win-prof `86dd462ebad979855ac7119017a813fe9748f9ad` into libdd-c
based on `origin/main` `a5abcc8`, branch
`r1viollet/prof-16455-extract-profile-core`. The source checkout was clean and
unchanged. No SDK, transport or Windows capture code was migrated.

The C11 implementation retains one engine and the original progressive nanopb /
16 KiB staging / Zstd streaming algorithm. Public API differences and ownership
are in [design.md](design.md); pins, notices and intentional source changes are
in [provenance.md](provenance.md). C++ is used only in the benchmark and consumer
example. No memory/compression policy changes were made.

## Paired extraction measurements

Raw data: [macos-arm64.csv](measurements/macos-arm64.csv),
[environment and input hashes](measurements/macos-arm64.json).

- Apple M4 Max, macOS arm64. Homebrew Clang/Clang++ 20.1.8, compiler-default
  GNU17 mode for the C11 source, Release `-O3 -DNDEBUG`, no sanitizers/LTO,
  PIC/hidden C library on both sides. Explicit C11 is validated separately below.
- Same C++ driver, malloc/free callbacks and requested-size accounting. Before
  links the **unmodified pinned C source**, using its sized constructor; after
  links the extracted C source with the canonical constructor. Same ordered
  definitions, period, values, timestamps, metadata and sink.
- Nine repetitions per side and workload. Fresh process for each result; side
  ordering alternates each repetition. No other validation/build was deliberately
  run alongside the final timed measurement. Host scheduling remains uncontrolled.
- Warm up with 1,000 repeated observations and a full serialize/reset/output-free
  cycle. Then record 100,000 timestamp-present observations, including epoch zero.
  Repeated uses preinterned 16-frame stacks/labels; unique creates one location
  and 16-frame stack per observation; deep uses 256 frames; labels creates a
  unique string-valued label per observation. Recovery runs the unique spike then
  five exports with 100 repeated observations each.
- Ingestion includes metadata setup/interning needed by each workload. Serialize
  includes encoding, compression and the caller's vector sink. Lifecycle measures
  serialize + reset + freeing caller output, not ingestion. Timings are elapsed
  wall time. Separate user+system process CPU is measured with `getrusage` around
  the same phases; compression-only CPU was not instrumented.

Median milliseconds, **before / after**:

| Workload | Ingest | Serialize | Complete output lifecycle | Lifecycle delta |
| --- | ---: | ---: | ---: | ---: |
| Repeated | 1.142 / 1.120 | 18.494 / 18.611 | 18.497 / 18.614 | +0.63% |
| Unique | 22.909 / 22.377 | 27.380 / 27.613 | 27.468 / 27.731 | +0.96% |
| Deep | 1.122 / 1.093 | 123.283 / 122.134 | 123.290 / 122.139 | -0.93% |
| Labels | 24.455 / 24.090 | 29.997 / 30.370 | 30.314 / 30.670 | +1.17% |
| Recovery, six exports | 22.806 / 22.563 | 28.001 / 27.984 | 28.176 / 28.138 | -0.14% |

Median **process CPU** milliseconds, before / after:

| Workload | Ingest CPU | Serialize CPU | Lifecycle CPU |
| --- | ---: | ---: | ---: |
| Repeated | 1.142 / 1.121 | 18.460 / 18.578 | 18.463 / 18.586 |
| Unique | 22.886 / 22.335 | 27.345 / 27.590 | 27.433 / 27.699 |
| Deep | 1.123 / 1.093 | 123.165 / 122.072 | 123.172 / 122.078 |
| Labels | 24.447 / 24.072 | 29.994 / 30.360 | 30.311 / 30.660 |
| Recovery | 22.792 / 22.554 | 27.957 / 27.929 | 28.100 / 28.083 |

Median wall deltas span -2.65% to +1.25%; CPU deltas span -2.67% to +1.22%.
Serialization CPU medians are -0.89% to +1.22%. These measured nonzero changes
are not a claimed speedup or proof of exact cost equivalence. Ranges overlap;
repeated after has a 24.733 ms serialization outlier. This is a noisy nine-pair
measurement, not a general performance-equivalence guarantee. A consumer with a
tight CPU budget should repeat on its target host. Raw rows retain all outliers.

### Memory and output

Every requested-core byte count, measured core allocation count, retained-capacity
sequence and compressed-output byte count is **identical before/after in all nine
repetitions**. Core allocations exclude creation/warm-up and include ingestion,
serialization/reset and recovery. Repeated/deep each allocate four times to grow
observation capacity, not once per observation. Focused warmed-record tests verify
zero allocations within existing capacity.

All sizes below are bytes and are common to both implementations:

| Workload | Core allocation calls | Core peak requested | Core after final reset | Caller max output capacity | Compressed bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Repeated | 4 | 10,588,308 | 7,442,580 | 190,272 | 105,991 |
| Unique | 999 | 40,737,204 | 40,737,204 | 1,048,576 | 838,964 |
| Deep | 4 | 10,588,308 | 7,442,580 | 337,792 | 274,151 |
| Labels | 368 | 33,537,940 | 32,330,244 | 570,560 | 298,370 |
| Recovery | 1,002 | 40,737,204 | 1,610,036 | 1,048,576 | 847,679 total |

Initial requested core storage is 1,544,340 bytes for this two-column config.
A creation-only public allocator trace shows the final allocation, made by
`prepare_workspace`, is 976,401 bytes for the reusable Zstd workspace. Other
initial profile/configuration/table/arena/observation storage totals 567,939 bytes.
These sizes are platform/configuration-specific, not API guarantees. Serializer
input/output staging adds 32,768 bytes on the stack, plus call frames/Zstd stack.
No complete uncompressed profile is allocated. The library owns no accumulated
compressed output; the measured vector sink is caller policy.

Output capacity is the largest vector capacity observed after a serialization,
not total output allocation traffic or transient peak while vector growth holds
old and new buffers. The sink copies staging bytes into its owned output; a file
sink avoids that accumulation. `serialize_ms` includes this caller cost. It does
not isolate Zstd CPU from protobuf encoding. Those decompositions are follow-ups,
not incidental extraction optimizations.

Immediately after reset of the unique spike, 40,737,204 requested bytes remain.
Recovery's six successive post-reset sizes are identical on both sides:

```text
40737204;40737204;40737204;1114412;1610036;1610036
```

This is the preserved demand-history trim followed by regrowth of normal floors,
not evidence of an uncompressed serialization buffer. String aging remains tied
to successful output followed by reset, not failed-only attempts or HTTP delivery.

Median whole-process peak RSS before/after is approximately 13.12/13.12 MB repeated,
64.78/64.75 MB unique, 13.12/13.42 MB deep, 54.43/54.43 MB labels and 64.80/64.83 MB
recovery (decimal MB). `getrusage` peak includes allocator/runtime/output overhead;
it is not live core storage, not an RSS-after-reset measurement, and is not
summed with requested-core bytes.

### Reproduce

From libdd-c, with the exact source checkout supplied separately:

```sh
python3 profiling/tests/compare_extraction.py \
  --source /path/to/pinned/dd-win-prof \
  --build-dir /tmp/ddc-comparison \
  --output /tmp/ddc-comparison.csv \
  --samples 100000 --repetitions 9 \
  --cc /path/to/clang --cxx /path/to/clang++
```

On this Mac the PATH-selected GNU `ar` produced incompatible archives with LLVM
20. Use a **fresh build directory** and add
`--cmake-arg=-DCMAKE_AR=/usr/bin/ar --cmake-arg=-DCMAKE_RANLIB=/usr/bin/ranlib`.
The checked-in environment records the actual command and compiler. This is a
host-tool selection issue, not a library build-rule workaround.

Subsequent runner-only review fixes select `Release` explicitly, resolve executable
paths with CMake `TARGET_FILE` expressions, emit forward-slash CMake paths and
record configured C/C++ compiler identities without requiring `cl --version`.
The two isolated command-selection tests fail against the old runner and pass
with the fix, including a `Release/*.exe` layout and paths containing spaces.
A local single-config smoke comparison completed all five workloads (ten rows,
1,000 samples, one repetition), with identical paired allocation/memory/output/
retention metrics. This smoke run does not replace the 90-row measurements above.

### Windows x64 follow-up

After an explicitly approved checkout move and worker registration, the restarted
worker executed MSVC 19.44.35229.0, CMake 4.5.0, Visual Studio 17 2022 x64 Release
(`/O2 /Ob2 /DNDEBUG`). Job `20261113T130700Z-run-script-libdd-c-0fbf921e`
passed all seven CTests, standalone C/C++ consumers and five benchmark workloads.
A real Visual Studio multi-config paired run completed ten rows, 1,000 samples and
one repetition per workload/side. Every requested-core memory metric, allocation
count, output capacity, compressed size and retention sequence matches exactly.
Process working-set sizes differ; they are not live core memory. These are smoke
results, not a Windows performance comparison. Short process CPU intervals often
quantize to zero here.

The first job (`20261113T125723Z-run-script-libdd-c-07d21c1b`) exposed a benchmark
include-order bug: `psapi.h` preceded its required Windows type definitions.
`windows.h` now comes first, with a narrow formatter exclusion. No engine or
compression code changed. COFF namespace checking is now part of CTest, with
focused parser rejection tests.

Evidence: [Windows smoke CSV](measurements/windows-x64-smoke.csv),
[runner metadata](measurements/windows-x64-smoke.json) and
[validation summary](measurements/windows-x64-validation.json). Worker logs,
raw COFF inventory, CMake caches and fixture remain under
`win-sync/winshare/artifacts/libdd-c-validation-20261113T140703387`.
The fixture was exported in job `20261113T131428Z-run-script-libdd-c-b56a385d`.
Repeat with `profiling/tests/validate_windows.ps1` through the registered worker;
its optional pinned baseline is a read-only staged shallow clone at
`Z:\winshare\artifacts\libdd-c-baseline-86dd462e.git`.

The original 90-row Mac data and input hashes remain unchanged. Two subsequently
changed input files at the Windows follow-up are recorded in
[the provenance proof](measurements/macos-post-validation-proof.json): the Windows
benchmark include block and test-only CMake symbol registration. The CI follow-up
below also changes decoder discovery inside the test-only CMake block. Both CMake
changes are inactive in measured builds. Old/current Mac benchmark preprocessing is identical
with diagnostic `__LINE__` values normalized. All other recorded inputs still
match their original hashes.

## Correctness and source consumption

Executed:

- macOS arm64 Release: all seven root CTest entries pass in a fresh explicit-C11
  build after relocation (comparison runner, COFF parser, production symbols,
  normal, forced collisions, C consumer, C++ consumer).
- Windows x64 MSVC Release: the same seven CTest entries pass, including native
  `dumpbin` inspection. Standalone source consumers also build/run without a test
  decoder. Native multi-config comparison execution is recorded above.
- Independent standalone `profiling/examples` CMake source consumer: C11 and C++11,
  `-Wall -Wextra -Werror -pedantic`, both executables build and run. No decoder or
  test target is needed by this standalone consumer. A second parent-project
  probe with a conflicting `zstd.h` also builds/runs. It fails without the CMake
  `BEFORE` include ordering, confirming private headers take precedence over
  inherited parent includes (`/tmp/libdd-c-parent-headers/{before,after}.log`).
- Ubuntu 22.04 x64/glibc 2.35, GCC 11.4, CMake 3.22.1 on `fullhost-r1`, isolated
  `/tmp/libdd-c-extraction.4gY987`: Release tests and both consumers pass. Test-only
  upstream Zstd 1.5.7 fallback is built from the pinned archive. Its legacy decoder
  emits GCC maybe-uninitialized warnings; no production flags are propagated.
- Linux Debug ASan+UBSan: all four tests pass (normal, collisions and both
  consumers). Allocation-failure sweeps, allocator balance/destroy, atomic retry
  and spike recovery are included.
- Pinned Clang-format/Clang-tidy 20.1.8: `ci/check-format.sh --native` passes, and
  production engine/public-header analysis passes with the documented local
  portability/cognitive-complexity exceptions. Docker is stopped, so the image
  wrapper itself was not run. Format checks now cover the optional C++ files too.
- Mach-O and ELF production symbol inventories pass: 11 public API definitions
  and only `ddc_profile_private_*` vendor definitions. Mach-O has 223 private
  definitions. The checker caught an inherited unprefixed
  `g_ZSTD_threading_useless_symbol`; it is now prefixed. Test/collision/timing
  entry points do not enter the production archive. Instrumented archives are
  excluded from this production symbol test because sanitizers add compiler symbols.
  COFF has 11 public and 222 private definitions, plus 62 MSVC-emitted COMDAT data
  definitions: decorated string literals, `__real@`/`__xmm@` constants and
  `__isa_available_default`. Those data names are explicitly exempted; arbitrary
  unprefixed functions/data still fail. Undefined references and static definitions
  are not counted. Parser tests reject missing API definitions, vendor names and
  function definitions disguised with an exempt compiler-data name.
- With test fallback enabled on Linux, `cmake --install` installs no artifacts,
  including no independent decoder library/headers.
- The original source's semantic fixture, the extracted Mac fixture and the
  extracted Windows fixture are compressed byte-identical. All independently
  decode to 432 protobuf bytes using upstream Python Zstd and generated Google
  pprof classes, with matching values/order, timestamps (including epoch zero),
  period, labels/units and metadata references.

The focused suites retain timestamp-distinct/untimed-saturating semantics,
definition order, copied UTF-8/embedded-NUL configuration, numeric zero labels,
forced collisions, OOM/atomic retry, sink retry, stale IDs, three-export aging,
indirect references, repeated/failed-only export-clock behavior, deep packed stacks,
spike recovery, compaction failure and allocator balance. Additional extraction
checks exercise seven ordered columns across reset and sink failure after an
accepted output chunk, followed by byte-identical retry.

Optional generated-schema validation:

```sh
python3.13 -m venv /tmp/ddc-decoder
/tmp/ddc-decoder/bin/pip install -r profiling/tests/requirements.txt
/tmp/ddc-test/profiling/ddc_profiling_test_normal /tmp/after.pprof.zst
/tmp/ddc-decoder/bin/python profiling/tests/validate_fixture.py /tmp/after.pprof.zst
# Supply the original aggregation_tests fixture as a second argument to compare.
```

## CI dependency follow-up

The first CI execution failed before compilation: Linux jobs could not download
the fallback decoder through the GitHub-denying proxy, and the Windows job did
not have CMake on PATH. The rebuilt Linux image includes `libzstd-dev`, pkg-config
and Python. Test discovery accepts system Zstd >= 1.5.5; the pinned upstream 1.5.7
fallback is unchanged. Linux CI normal and ASan/UBSan jobs passed with the rebuilt
image (`2251089233` and `2251089235`), including Clang-tidy. Windows CI uses the
existing mirrored dd-trace-py Windows build image, pinned by digest, for MSVC and
Python. It locates Visual Studio 2022's bundled CMake using
`ci/setup-windows.ps1`; build outputs stay inside the disposable container.

On macOS arm64 with LLVM 20.1.8, an independent upstream Zstd 1.5.5 static library
passes all seven CTests. Dependency downloads were disabled and the fallback
source path deliberately absent. With the old version requirement, the same
configuration rejects 1.5.5 and fails at the unavailable fallback; with the fix,
configuration and tests pass without creating a FetchContent directory. These
changes do not affect production dependencies, compression or measured builds.

## Coverage limits and follow-ups

- Windows coverage is MSVC x64 Release, not Windows sanitizers, arm64, MinGW or
  clang-cl. Worker registration was the user-approved infrastructure exception;
  default sync projects and foreign checkouts were not changed.
- macOS ASan/UBSan executables time out with both Apple Clang and LLVM 20; an empty
  `int main(void) { return 0; }` sanitizer executable also times out. These attempts
  are not passes. Diagnose the host sanitizer environment separately; Linux
  sanitizer results above are actual executed coverage.
- Visual Studio multi-config execution is covered; Ninja Multi-Config is not.
  Local `ninja` is a depot-tools shim without a backing binary. No tool was installed.
- Earlier Linux GCC execution predates the additional validation-only Python/CMake
  checks; the later Linux Clang CI jobs execute them. The production engine and
  vendor sources are unchanged.
- No Linux arm64, musl, Windows arm64, 32-bit or big-endian execution is claimed.
- No real SDK or dd-win-prof consumer migration was executed. The real standalone
  C/C++ source consumers are validated; future adapter mapping and the period /
  epoch-zero integration traps are documented in [migration.md](migration.md).
- High retention, serializer/Zstd CPU decomposition, workspace tuning and output
  accumulation policy remain separately measured follow-ups. These results are
  not a new Rust/v47 campaign or a general bounded-memory claim.
