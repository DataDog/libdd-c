# Profiling C API versus shipped libdatadog v47

Opt-in, unprofiled Linux benchmark. It compares the complete public-API lifecycle,
not C versus Rust as languages or isolated compression algorithms. It is not part
of the default build and does not impose a performance pass/fail threshold.

## Run

Requires Linux x86_64 glibc, Git, GCC/G++ with C++17, CMake >= 3.21, Python >= 3.10
with assertions enabled, Bash, tar, taskset, file, ldd, sha256sum, lscpu and readable
`/proc/self/smaps_rollup` and `/proc/self/status`. Independent decoding uses the
system `libzstd.so.1` through ctypes, including `ZSTD_decompressBound`. No Python
packages or profiler are needed.

Provide a cached official release archive:

- Release: `https://github.com/DataDog/libdatadog/releases/tag/v47.0.0`
- Asset: `libdatadog-x86_64-unknown-linux-gnu.tar.gz`
- SHA256: `6a2c4c96993a29d6d4ef5cfb1c80715e32691a3441b8679936feaefd9b40d098`

The runner never downloads anything. Use an existing archive by setting `archive`
to its path, or download the official asset once:

```sh
archive="$(mktemp -d)/libdatadog-x86_64-unknown-linux-gnu.tar.gz"
curl -fL --retry 2 \
  https://github.com/DataDog/libdatadog/releases/download/v47.0.0/libdatadog-x86_64-unknown-linux-gnu.tar.gz \
  -o "$archive"
```

The runner verifies the pinned SHA256 before extraction. A missing or mismatched
archive fails before creating the output directory. Choose an allowed CPU from
`taskset -pc $$` and use an idle machine. From the repository root, run the following
with an allowed CPU in place of `2`:

```sh
output="$(mktemp -d)/run"
python3 benchmarks/v47/run.py \
  --candidate HEAD \
  --v47-archive "$archive" \
  --cpu 2 --output "$output"
```

The fresh output directory is outside the source checkout; nothing is written into
the candidate's working tree. Results are in `"$output/summary.csv"` and
`"$output/comparisons.csv"`.

`--candidate` defaults to HEAD and resolves to a full committed revision. Production
inputs come from `git archive`, never uncommitted files. The candidate must have the
current string-view profiling API and shared `vendor/` build layout. The benchmark
harness itself is copied from the invocation directory and hashed separately.

The command builds, runs the full correctness gate, independently decodes its
outputs, runs timings, validates and summarizes. There are 28 gate processes,
196 timing processes, 424 decoded fixtures and 212 semantic groups. Seven fresh
processes per backend/recipe are timed. Independent decoding can take several
minutes; do not treat it as a hang or replace it with a smaller gate.

Both C and the C++ driver use `-O3 -g -DNDEBUG`; C is PIC. The current C library
and its private dependencies are linked statically. V47 is statically linked from
the verified shipped archive, not rebuilt. Both use their default allocators;
allocator/loader overrides are rejected. Host/toolchain/affinity, relevant build
environment, source/driver/binary hashes and commands are recorded in the output.
No global affinity or governor configuration is changed.

## Recipes and accounting

Each recipe uses 100,000 inputs, timestamped and untimestamped:

- Shared stack at depth 16 and 256.
- Unique stack at depth 16 and 256.
- Unique `thread_name=worker-i` labels at depth 16.
- Churn: 100 exports of 1,000 unique depth-16 inputs.
- Separately named `shared256_preinterned`: record-only after setup.

Ordinary recipes re-intern the complete stack and labels for every input. All
recipes seed 256 function/location entries per generation, including shallow
stacks. Functions have empty names/files; locations have addresses 0..255, with
the first address replaced by i+256 for unique/churn inputs. Each input carries
10,000,000 ns CPU and 20,000,000 ns wall time; the CPU period is 10,000,000 ns.
Timestamped inputs use positive end timestamps i+1. Untimestamped shared inputs
coalesce. Every new generation is reseeded.

Combined cost is the **per-process sum** of create, seed/reseed, ingest, serialize,
required reset, output release and destroy. The reported aggregate is the median
of seven such sums, not a sum of phase medians. These are pinned
`CLOCK_MONOTONIC` elapsed batches, not hardware CPU cycles. Process startup,
fixture/CSV writing, byte-view access, size bookkeeping and memory snapshots are
outside timing.

C's output vector/sink collection is inside serialize. Both backends retain the
complete compressed output until output release. V47 serialize already rotates
its ordinary interners, so an additional compatibility reset is omitted and its
required-reset field is zero. Its native rotation cost remains inside serialize.
C's explicit reset is timed. Reseeding and output release remain charged.

`required_reset_median_ns` is the median **total over all exports** in a process.
`required_reset_mean_per_export_median_ns` is the median of each process's total
reset time divided by its export count. For churn that divisor is 100; it is not
a median or percentile of individual reset calls. Those calls remain in stage CSVs.

Both encoders use Zstd level 1, but C fixes windowLog=17 while v47 uses its default.
Wire tables, serializers, ownership and retained-capacity policies differ.

## Correctness and results

The deterministic schedule uses seed 1645547, shuffles cases each repetition and
alternates backend permutations with per-case offsets, giving 4/3 positions over
seven repetitions. Each child is pinned to the explicitly selected CPU.

The independent Zstd/protobuf decoder checks definitions, period, function and
location identities, frames, labels/timestamps, values, sums, multiplicities and
profile timing against the recipe and matches normalized C/v47 semantics.
Compressed bytes need not match between encoders or across future C revisions.
Mutated sample-definition and wrong-workload fixtures must be rejected.

The validator checks schedule/commands against observed recipes, every phase sum,
all memory checkpoint identities, file hashes, build/actual/gate/timing binary
identity and manifest/CSV equality. A pre-timing certificate binds the inputs,
semantic report and actual gate fixtures to the binaries. Wrong-workload,
mismatched-binary and stale-observation corruption controls must be rejected.

Key outputs:

- `run-config.json`: resolved candidate commit, CPU and input/binary hashes.
- `logs/`: exact commands, host/toolchain, build/linkage and stage results.
- `gate/`, `fixtures/`, `semantic-report.json`, `semantic-certificate.json`.
- `timing/`, schedules/manifests and `raw-runs.csv`/`raw-memory.csv`.
- `summary.json`/`.csv`: combined median/min/max, phase/reset summaries, sizes,
  exact memory snapshots from each backend/recipe's median-cost repetition.
- `comparisons.csv`: explicit C and v47 times and numerator/denominator ratios.

Memory is checkpoint RSS, PSS and Private_Clean+Private_Dirty from
`/proc/self/smaps_rollup`, not requested allocator bytes or private commit. Peak
is the maximum reported post-exec VmHWM across the selected repetition's
checkpoints, not phase-local. Kernel counters are approximate. Launcher-inclusive
`getrusage` peak is diagnostic-only. Raw snapshots preserve all seven repetitions;
selected-repetition snapshots are not confidence intervals.

Replay validation or summaries without rebuilding or rerunning timings:

```sh
python3 "$output/harness/run.py" validate
python3 "$output/harness/summarize.py"
```

Do not use Python `-O` or `PYTHONOPTIMIZE`. Keep failed output directories for
diagnosis and use a new directory for a new campaign. No retries are automatic.

The driver and independent decoder are extracted from the validated profiling
public-API comparison harness. This target keeps only the current C API and v47,
without historical third-backend comparisons or platform/instrumentation modes.
