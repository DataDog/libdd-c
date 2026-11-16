# Encoded stack payloads (PROF-16455)

## Decision

Keep the capped implementation for the requested timestamped/shared-stack use
case. It substantially reduces serialization time without increasing retained
stack payload storage. It is not a general ingestion speedup: eager preparation
costs more for new stacks, and stacks never recorded are an unfavorable case.
These are local, unprofiled results, not a remote ddprof campaign or release gate.

The public constant `DDC_PROFILE_MAX_STACK_DEPTH` is 256. Longer requests return
`DDC_PROFILE_LIMIT` before reading frames or modifying the output ID. They are
not truncated. This input-domain restriction was explicitly approved during the
implementation. Function signatures, status values, public layouts and exported
symbols are unchanged. There is no new per-instance tuning knob.

## Representation and costs

Before: the stack key retained `8 * depth` bytes of generation-scoped IDs.
Serialization cached its packed length, but still looked up every frame's wire
ID and called nanopb's varint encoder for every emitted sample.

Now: validate each supplied generation ID and build a local array of 32-bit
location wire IDs. This exact array is the interning key. Hash/equality inspect
all its bytes and its length; collisions cannot merge different stacks. On a
new-stack miss, calculate its packed size and append canonical varints to the
same arena allocation, provided the varints fit in the space saved by shrinking
the key. The cached tail is not part of the key.

For `n` frames and packed length `k`, retained payload is `4n + k` when `k <= 4n`.
Otherwise it is just `4n`, and output uses the existing nanopb varint encoder on
the stored wire IDs. Thus retained payload, including alignment, never exceeds
the original `8n` allocation (empty stacks retain the existing minimum slot).
Five-byte wire IDs can exercise the uncached path. This is a per-stack budget,
not a global bound on metadata or observation memory.

A separate bounded/selective side cache would preserve the original keys but add
storage, cache lookup/replacement policy and misses to serialization. Keeping
both full 64-bit keys and packed copies would grow storage for every unique
stack. Shrinking the exact key funds the encoded payload without either policy.
It still prepares eligible unique stacks eagerly, including ones never used.

Every `intern_stack()` call validates and converts its input. Hits hash/compare
`4n` key bytes rather than `8n`, but do not encode varints. Only misses prepare
the retained payload. That cost moves into ingestion, not outside the benchmark.
Conversion uses 1,024 bytes of local stack scratch and no temporary heap storage.
The allocator counters below do not measure this stack scratch. Existing entry,
map and arena growth can still allocate on a new-stack miss.

### Why cached wire IDs remain valid

* A location's wire ID is its immutable entry index plus one, assigned on insert.
  Validation occurs before discarding the generation bits. Different valid
  locations in the same generation cannot share a wire ID.
* Entries append within a generation. Growing the entry array copies those
  indices/wire values; arena payloads are separately allocated.
* Serialization interns type/unit/timestamp strings before obtaining emission
  pointers. These append entries and assign separate string-table indices. They
  neither renumber locations nor invalidate their cached wire values.
* Reset invalidates every public ID and clears the generation's entries/map and
  arena usage. No cached stack crosses a generation. There is no cache destructor,
  side allocation, independent retention clock or string reference to maintain.

The payload is filled before map publication. Allocation/map failure rolls back
its complete key-plus-tail allocation. Output does not modify it. Sink failure
therefore leaves samples and prepared bytes available for a byte-identical retry.
String TTL advances only at the unchanged successful-export/reset commit point.

### Output and retention

`emit_stack()` emits the same tag and length, then passes the prepared bytes to
`pb_write()`. Field order, leaf-first order, empty-stack omission, observation
ordering, untimed aggregation and saturation are unchanged. Input/output staging,
Zstd parameters/workspace, incremental sink ownership and reset/destruction
policies are unchanged. Smaller arena demand can reduce retained capacity under
the existing recovery policy; no new retention rule was introduced.

## Validation

* LLVM 20.1.8, explicit C11/C++11: all eight normal CTests pass, including forced
  collisions, symbol inventory and standalone consumers. All seven applicable
  UBSan CTests pass (the symbol inventory intentionally skips sanitizer builds).
* Added coverage: shared/distinct 256-frame stacks, exact prefix/order equality,
  empty stacks, 127/128 and synthetic 1-to-5-byte varint boundaries, uncached
  fallback, generation reset/reacquisition, repeated exports, construction OOM,
  partial sink failure/retry, allocator balance and the public depth limit.
* A white-box test forces configuration-string interning to grow the entry array
  during serialization, then appends another stack and reexports.
* Independent generated protobuf and upstream Python Zstd validation: 20 paired
  small fixtures and 20 paired full-size profiles have identical compressed
  bytes, raw protobuf bytes and decoded semantics/references/values/timestamps.
  The original four-sample semantic fixture also remains byte-identical.
* LLVM 20.1.8 formatting and production clang-tidy checks pass. Vendor sources
  are unchanged. Measured driver/production-input hashes match the final patch.
* Windows x64 Release passed on MSVC 19.44.35230.0 / Visual Studio 2022:
  eight CTests, standalone C/C++ consumers, COFF symbol audit (11 public,
  222 private and 62 compiler-data definitions) and five benchmark smoke cases.
  An immutable 85-file snapshot was SHA-256 verified before building in a separate
  `C:\Repos` directory. The existing independent Zstd 1.5.7 decoder was reused
  offline. The Windows semantic fixture is compressed-byte-identical to the Mac
  baseline/candidate and passes independent generated-schema decoding.
  [Windows evidence](measurements/encoded-stacks/windows/validation-result.json).
* Linux x64 / glibc 2.35: GCC 11.4 ASan+UBSan Debug and Clang 16.0.6
  optimized UBSan each pass all seven applicable CTests, the semantic export and
  five benchmark smoke workloads. ASan leak detection, use-after-scope and
  use-after-return checks are enabled; neither sanitizer recovers from errors.
  No sanitizer diagnostics or build warnings were reported. Both semantic
  exports match the Windows/Mac fixture byte-for-byte and decode independently.
  The pinned independent decoder was reused offline. These are correctness
  checks, not a Linux performance comparison.
  [Linux evidence](measurements/encoded-stacks/linux/summary.json).
* Initial Clang 16 ASan tests had intermittent silent segfaults. An empty Clang
  ASan program reproduces the failure in 6/20 launches with the same options;
  GCC's empty program passes 20/20. The failed run/probes are retained in
  [initial-clang](measurements/encoded-stacks/linux/initial-clang/); no Clang
  ASan pass is claimed. The successful GCC run uses no sanitizer suppressions,
  application changes or ASLR changes.
* ASan remains unavailable on the local Mac: an empty `main()` times out after
  five seconds with both LLVM 20 and Apple Clang ASan+UBSan. UBSan-only runs
  normally. No remote profiling run or cross-platform performance claim is made.
  Retained Mac probe evidence: [validation](measurements/encoded-stacks/validation.json).

## Measurement method

Baseline: `7c3bd7ce1301f5cb1ff108d9715d6f32d2f7c1be`. Candidate production
inputs were committed in `9e9b88886edc6cc442bb47b12448ba6e3ecdf657`, with SHA-256
inputs recorded in [metadata](measurements/encoded-stacks/capped/metadata.json).
Apple M4 Max, macOS 26.7.2 arm64, LLVM 20.1.8, Release `-O3 -g -DNDEBUG`, C11
PIC/hidden library and C++11 POSIX driver. Both core objects contain DWARF debug
information. No profiler was run or downloaded. Desktop scheduling/CPU placement
were not controlled; outliers were not discarded.

The **same driver source** is compiled against each version, with the same
allocator, collecting sink, workload loops and flags. This is a new matrix, not
a comparison against the extraction report's differently shaped inputs.
`bench.cpp` is unchanged. Nine repetitions alternate fresh-process A/B order by
repetition plus case index: 252 rows, 14 cases, two implementations. Each process
warms one generation of the same workload with at most 1,000 inputs, resets, then
measures new generation-local construction again. Creation/destruction and warmup
are excluded from timings; all requested live bytes remain accounted for.

Metadata setup and first interning of every stack are timed. `ingest_ms` includes
setup, stack construction and recording. A `*-reintern` case also calls
`intern_stack()` on every input. Unique cases preconstruct 100,000 stacks and
reintern each once while recording: 200,000 total interning calls, all charged to
ingestion. `combined_ms` is an outer timer including setup, construction,
recording, serialization, reset, output freeing and input-vector teardown, rather
than the sum of independently measured medians. User+system CPU times, separate
construction/record/reset/output-free costs and requested core memory are in the
[raw CSV](measurements/encoded-stacks/capped/raw.csv).

Default inputs: 100,000 records, depth 16 (`shallow`) or 256 (`deep`), one shared
stack. `multi-deep` cycles 16 stacks. Timed and unique cases emit 100,000 samples;
untimed shared cases emit one. `empty` has depth zero and emits 100,000 samples.
`unused-deep` interns 10,000 distinct stacks but records/emits none.
`repeated-exports` emits the same 100,000 samples twice (200,000 total).
`recovery` records 100,000 distinct shallow stacks, then five reset generations
of 100 shared-stack records (100,500 input/emitted samples total).

The collector is caller-owned. Reported output capacity is the peak sum of live
collector capacities, including both outputs in the repeated-export case.
Compressed bytes sum all exports. Requested core bytes exclude caller input,
collector memory, allocator overhead and stack memory; they are not RSS.

### Wall-time medians, milliseconds (baseline → candidate)

| Case | Ingestion | Serialization | Combined |
|---|---:|---:|---:|
| shallow-id | 1.056 → 0.994 | 18.855 → 12.740 | 19.890 → 13.725 |
| shallow-reintern | 2.825 → 2.656 | 18.855 → 12.597 | 21.680 → 15.260 |
| deep-id | 1.054 → 0.971 | 125.317 → 16.142 | 126.302 → 17.121 |
| deep-reintern | 24.609 → 20.844 | 123.650 → 16.049 | 148.395 → 36.962 |
| multi-deep | 25.912 → 20.831 | 126.783 → 18.208 | 152.705 → 38.881 |
| unique-shallow | 21.125 → 21.409 | 26.787 → 19.635 | 48.426 → 41.206 |
| unique-deep | 92.587 → 103.718 | 149.596 → 28.138 | 247.055 → 132.361 |
| untimed-shallow | 2.356 → 2.233 | 0.008 → 0.008 | 2.367 → 2.244 |
| untimed-deep | 24.601 → 19.631 | 0.030 → 0.028 | 24.641 → 19.669 |
| unique-untimed | 23.835 → 27.131 | 18.794 → 12.305 | 44.005 → 39.217 |
| unused-deep | 5.249 → 6.447 | 0.582 → 0.575 | 5.908 → 7.053 |
| repeated-exports | 25.237 → 21.660 | 249.960 → 32.213 | 274.982 → 53.921 |
| recovery | 22.427 → 23.654 | 26.810 → 19.590 | 49.268 → 43.195 |
| empty | 1.541 → 1.518 | 11.246 → 10.915 | 12.734 → 12.416 |

### Spread and other lifecycle costs, milliseconds

Ranges are min/max over all nine repetitions. Reset/free is the median of their
per-trial sum; each individual phase is also retained in the CSV. CPU is combined
process user+system time, not wall time. Sub-microsecond phase differences should
not be interpreted as gains.

| Case | Combined wall range, baseline | Candidate | Combined CPU medians | Reset + output-free medians |
|---|---:|---:|---:|---:|
| shallow-id | 19.373–23.020 | 13.103–24.454 | 19.887 → 13.721 | 0.0017 → 0.0019 |
| shallow-reintern | 21.279–23.405 | 14.700–21.309 | 21.664 → 15.240 | 0.0022 → 0.0016 |
| deep-id | 124.025–129.620 | 16.502–17.572 | 126.092 → 17.102 | 0.0022 → 0.0018 |
| deep-reintern | 147.023–153.674 | 35.857–39.404 | 148.341 → 36.900 | 0.0027 → 0.0017 |
| multi-deep | 149.857–157.450 | 37.651–40.215 | 152.051 → 38.845 | 0.0022 → 0.0020 |
| unique-shallow | 46.687–51.287 | 39.449–46.860 | 48.350 → 41.196 | 0.0997 → 0.0749 |
| unique-deep | 238.894–248.438 | 128.533–135.338 | 246.719 → 132.235 | 1.4944 → 1.0561 |
| untimed-shallow | 2.246–2.510 | 2.098–2.254 | 2.368 → 2.244 | 0.0008 → 0.0008 |
| untimed-deep | 23.846–25.345 | 19.333–21.920 | 24.633 → 19.663 | 0.0015 → 0.0015 |
| unique-untimed | 42.149–48.563 | 35.535–42.553 | 43.795 → 39.217 | 0.1010 → 0.0564 |
| unused-deep | 5.489–6.581 | 6.750–7.622 | 5.902 → 7.052 | 0.0771 → 0.0183 |
| repeated-exports | 271.516–284.275 | 52.369–54.791 | 274.362 → 53.786 | 0.0031 → 0.0025 |
| recovery | 47.093–51.515 | 40.797–46.532 | 49.249 → 42.959 | 0.1467 → 0.1134 |
| empty | 12.530–13.883 | 12.235–12.884 | 12.733 → 12.416 | 0.0017 → 0.0014 |

### Allocations and requested memory, bytes (baseline → candidate)

These counts/byte metrics are stable across repetitions. Initial requested core
memory is 1,544,340 bytes on both sides. Output capacities and compressed lengths
match in every raw row; full-size validation additionally compares actual bytes.

| Case/group | Core allocations | Requested peak | Retained after final reset | Output capacity | Compressed |
|---|---:|---:|---:|---:|---:|
| shallow timed, either ID mode | 4 → 4 | 10,588,308 → same | 7,442,580 → same | 143,040 | 104,426 |
| deep timed, either ID mode | 4 → 4 | 10,588,308 → same | 7,442,580 → same | 337,536 | 274,833 |
| multi-deep | 4 → 4 | 10,621,156 → 10,604,732 | 7,475,428 → 7,459,004 | 406,912 | 369,981 |
| unique-shallow | 984 → 742 | 43,817,236 → 39,809,780 | 40,671,508 → 36,664,052 | 1,048,576 | 912,044 |
| unique-deep | 12,584 → 9,209 | 236,290,092 → 180,300,676 | 233,144,364 → 177,154,948 | 2,097,152 | 1,088,381 |
| untimed-shallow | 0 → 0 | 1,544,340 → same | 1,544,340 → same | 212 | 212 |
| untimed-deep | 0 → 0 | 1,544,340 → same | 1,544,340 → same | 1,883 | 1,883 |
| unique-untimed | 990 → 748 | 47,211,796 → 43,204,340 | 44,066,068 → 40,058,612 | 1,048,576 | 783,425 |
| unused-deep | 1,149 → 842 | 24,463,108 → 18,862,524 | 24,463,108 → 18,862,524 | 131,072 | 69,347 |
| repeated-exports | 4 → 4 | 10,588,308 → same | 7,442,580 → same | 675,072 | 549,666 |
| recovery | 987 → 745 | 43,817,236 → 39,809,780 | 1,610,036 → same | 1,048,576 | 913,924 |
| empty | 4 → 4 | 10,588,308 → same | 7,442,580 → same | 149,928 | 103,874 |

Recovery retained bytes after successive resets:

* Baseline: `40671508;40671508;40671508;1114412;1610036;1610036`.
* Candidate: `36664052;36664052;36664052;1114412;1610036;1610036`.

### Construction and unfavorable results

Preparing 100,000 distinct deep stacks costs **52.211 → 66.209 ms** in the
construction phase. Total unique-deep ingestion increases **12.0%**, while the
combined path drops **46.4%** because serialization saves much more. Unique-untimed
ingestion also increases (**23.835 → 27.131 ms**); combined time falls **10.9%**.

For 10,000 deep stacks never recorded, construction costs **4.690 → 5.894 ms**
and combined time **5.908 → 7.053 ms**, a **19.4% regression** with nonoverlapping
observed ranges. Do not use this patch as evidence that standalone interning is
faster. Empty-stack ranges overlap; no meaningful empty-stack gain is claimed.

Deep shared stacks improve with both reused IDs and per-input re-interning:
combined medians fall **86.4%** and **75.1%**, respectively. Shallow shared medians
fall about **30%**, with an outlier/overlap retained in the results. No causal
CPU attribution beyond the changed operations is claimed without a profiler.

An earlier unrestricted implementation is retained under
[full-cache](measurements/encoded-stacks/full-cache/): 324 raw rows and a
reconstructing production/CMake patch. It allocated temporary key storage on
every interning hit above 256 frames. Untimed 257-frame and 4,096-frame combined
medians regressed `24.637 → 29.433 ms` and `37.010 → 47.990 ms`, with 100,001 and
10,001 extra allocations respectively. Reject that unrestricted variant. The
approved 256-frame cap removes this heap conversion path entirely; longer-stack
rows are excluded explicitly from the final matrix, not presented as improvements.

## Artifacts and reproduction

See root [test-instructions.md](../../test-instructions.md) for exact commands.
The [capped dataset](measurements/encoded-stacks/capped/) contains raw timings,
input/compiler/binary hashes and independent-decode evidence. Full-size compressed
profiles are retained outside the checkout in
`/tmp/libdd-c-stack-cache/capped-build/full-validation/`; their hashes and decoded
checks are in `full-profile-decode.txt`. Regenerate them with the runner's
`--validation-samples 100000` option. Signed commit `9e9b888` is published on
`r1viollet/prof-16455-extract-profile-core`, updating the existing draft PR.
No new PR or external comment was created.
