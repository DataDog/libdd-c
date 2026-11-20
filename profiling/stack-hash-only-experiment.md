<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright 2026-Present Datadog, Inc. -->

# Rejected experiment: 64-bit hash-only stack identity

PROF-16455. This branch is an archive, not a proposed production change.
**Retain exact stack equality from [PR #18](https://github.com/DataDog/libdd-c/pull/18).**

## What was tested

Baseline: `f82cd47edddb435645883e7bd992e910a4362456`, the pinned PR #18 head.
Both backends already retain a single packed-varint stack representation. These
are fresh measurements, not results from the earlier duplicate-storage removal.

The candidate compares stack kind, actual frame depth and the full 64-bit
`rapidhash` digest instead of comparing packed bytes. Packed length is not an
identity guard. Equal digests at equal depth intentionally reuse the first stack
and can silently misattribute samples. Strings, mappings, functions, locations
and labels still use exact equality.

Packed payload ownership and serialization are unchanged, as are the public
API/ABI, 256-frame limit, generation/reset semantics, allocation rollback,
serialization retries, mapping flags, string-view API and caller-controlled
string retention. No allocator or retention-policy change was included.

The four implementation/test files match the measured candidate. This archive
adds only this note. The measured patch SHA-256 is
`dc0df712ef23f5a3d66071f31d47636c6499575f17b739805aec6c574a00239c`.

## Measurement method

- Linux x86_64, Intel Xeon Platinum 8259CL, GCC/G++ 11.4.0, glibc 2.35,
  CMake 3.22.1. Matched Release `-O3 -g -DNDEBUG`, default allocator, CPU affinity 2.
  No sanitizer or profiler in primary measurements; no dependencies downloaded.
- Eight recipes: shared/unique stacks, depth 16/256, timestamped/untimed.
  Each fresh process ingests 100,000 inputs, then serializes, resets, frees its
  owned output and destroys the profile. Untimed means no sample timestamps.
- Ordinary per-input interning, not a cached/preinterned-ID fast path. Setup uses
  256 locations even for depth 16. Shared inputs reuse their ordered locations;
  unique inputs replace the first frame with a new location on each input.
  Labels are empty. Each input records CPU 10,000,000 and wall 20,000,000 ns;
  timestamped inputs use distinct timestamps.
- 96 primary processes: six repetitions per recipe/backend, balanced three times
  in each pair position, with reproducibly shuffled recipe order.
- 16 additional diagnostic processes count requested core allocations and
  internal capacities. They are separate from primary timing/RSS results.
- 16 ordinary gate fixtures were independently decoded with a protobuf checker
  and system Zstd decoder. All eight baseline/candidate pairs were compressed-
  byte-identical, with frame order, references, values and timestamps checked.
- Peak RSS is post-exec `/proc/self/status` VmHWM, not inherited `ru_maxrss`.
  Lifecycle is create + seed + ingest + serialize + reset + output free + destroy.
  Snapshot and fixture disk I/O are outside those measured phases.

## Results

Fresh medians, baseline to candidate. Negative lifecycle changes mean faster.
Ingest/lifecycle are milliseconds, reset is microseconds, RSS is MiB.

| Recipe | Ingest ms | Lifecycle ms | Lifecycle change | Reset us | Peak RSS MiB |
|---|---:|---:|---:|---:|---:|
| Shared 16, untimed | 11.771 to 11.988 | 12.083 to 12.296 | +1.8% | 0.392 to 0.402 | 3.95 to 3.97 |
| Shared 16, timestamped | 17.750 to 18.230 | 51.774 to 52.110 | +0.6% | 0.575 to 0.526 | 9.73 to 9.75 |
| Shared 256, untimed | 65.012 to 64.487 | 65.335 to 64.825 | -0.8% | 0.377 to 0.435 | 3.93 to 4.00 |
| Shared 256, timestamped | 72.364 to 72.408 | 116.174 to 116.796 | +0.5% | 0.777 to 0.938 | 9.73 to 9.81 |
| Unique 16, untimed | 76.921 to 85.456 | 124.992 to 135.017 | +8.0% | 61.538 to 69.783 | 32.95 to 36.46 |
| Unique 16, timestamped | 66.004 to 73.068 | 133.110 to 140.931 | +5.9% | 49.074 to 54.248 | 30.14 to 33.61 |
| Unique 256, untimed | 176.837 to 169.004 | 242.568 to 235.775 | -2.8% | 285.134 to 297.265 | 69.29 to 72.89 |
| Unique 256, timestamped | 163.154 to 156.512 | 249.626 to 242.347 | -2.9% | 262.010 to 263.909 | 66.11 to 69.71 |

Six repetitions on one host do not establish confidence intervals. Shared-case
changes show no material overall benefit. Deep-unique untimed lifecycle was not
faster in every pair: paired changes ranged from -8.20% to +3.68%. One cycle per
process does not characterize long-lived retention or repeated-reset/churn cost.

## Why memory grows

The common key grows from 24 to 32 bytes; entries, intern buckets and retained-
string buckets grow from 32 to 40 bytes. The extra eight bytes affect every key
occurrence, including unrelated metadata and unused capacity, not just stacks.

At equal capacities, additional retained key storage is:

```text
8 * (entry_capacity + intern_bucket_count + string_bucket_count)
```

This adds 28 KiB after setup. In the deep-unique timestamped diagnostic, requested
live core before serialization grows from 64.698 to 68.702 MiB, exactly
4,198,400 additional bytes. Packed stack payload remains 37.091 MiB; arena,
sample storage and workspace are unchanged. Primary peak RSS grows by about
3.59 MiB. Requested bytes, spare capacity and process RSS are different metrics;
these results do not directly measure allocator-retained free pages.

The cached digest also avoids rehashing retained stack payloads during insertion
and table growth. Timing changes cannot be attributed solely to removing hit-path
byte comparisons.

## Validation and decision

- Baseline Release CTest: 7/7; candidate Release: 8/8; separate candidate UBSan
  Debug: 7/7. No ASan or Windows runtime validation in this campaign.
- Existing normal and forced-bucket-collision suites remain unchanged and enabled.
  Their baseline/candidate compressed fixture pairs are byte-identical.
- The focused full-digest collision test verifies deliberate same-depth merging,
  exact metadata, full high/low digest-bit comparison, kind/depth guards,
  aggregation onto the first payload, and stale-generation rejection. Restoring
  exact stack-byte equality makes its deliberate-merge assertion fail.
- Allocation accounting reconciles at every diagnostic checkpoint and returns to
  zero after destroy. Independent source and evidence reviews found no blockers
  under the explicitly probabilistic identity contract.

**Reject this implementation.** About 3% lower deep-unique lifecycle time does not
justify about 3.6 MiB higher peak RSS, 6-8% shallow-unique lifecycle regressions,
and silent collision risk. Do not repeat this common-key implementation without
a different hypothesis. This does not establish that every stack-specific layout
or hash-only design would lose.

A 128-bit fingerprint is a possible discussion point, not a measured alternative.
It would still be probabilistic. Hashing cost and storage layout need separate
measurement; simply enlarging this common key would affect unrelated metadata.
No 128-bit implementation was built or benchmarked.

## Evidence and reproduction

Raw source snapshots, binary hashes, commands, schedules, CSVs, every reset pause,
fixtures and reviews are retained under `temp/PROF-16455-stack-hash-only` in the
experiment owner's `win-sync` checkout and mirrored at
`/home/bits/prof-16455-stack-hash-only` on `workspace-fullhost-r1`. The raw bundle is
not attached to this PR; obtain it from the author before attempting a rerun.
It includes `RESULTS.md`, `REPRODUCE.md`, `summary.json`, `summary.csv`,
`source-provenance.json`, `semantic-certificate.json` and `independent-audit.json`.

The 1,085-file frozen manifest SHA-256 is
`dd963228be40e051f21db527d584179bb777b0d65f2a4e9cfcaddfd6a5dbb9fc`.
Checksums were verified locally and on Linux. The historical bundle records the
pre-publication state and remains unchanged by this archival PR.

With that bundle, use a new directory rather than overwriting frozen evidence:

```sh
bash harness/validate.sh
bash harness/build.sh baseline candidate baseline-diag candidate-diag
python3 -B harness/campaign.py gate
python3 -B harness/campaign.py check
python3 -B harness/campaign.py timing
python3 -B harness/campaign.py diagnostics
python3 -B harness/campaign.py summarize
python3 -B harness/audit.py .
```

These commands require the archived driver and cached decoder source described
in `REPRODUCE.md`; the library checkout alone is not the benchmark harness.
