# Profiling extraction provenance

First-party engine and tests: DataDog/dd-win-prof, exact commit
`86dd462ebad979855ac7119017a813fe9748f9ad` (PR #94),
`packages/profile-aggregation/{src,include,tests}`. Apache-2.0,
Copyright 2026 Datadog, Inc. No code was taken from dd-win-prof main.

## Intentional changes

- Public header `ddc/profiling.h`, opaque `ddc_profile` and `ddc_profile_*`
  symbols replace `profile_aggregation.h`, `pa_profile` and `pa_*`.
- One length-aware constructor replaces the legacy and sized constructors.
  The legacy `strlen` conversion is removed, not exposed as compatibility API.
- Source-consumer CMake target with optional regression tests and examples.
  No root install rules or unrelated Windows targets. Component include paths
  precede inherited parent paths so private headers cannot silently resolve to a
  consumer's different Zstd/nanopb/hash-table versions.
- Pinned formatting, braces, isolated declarations and explicit arithmetic
  parentheses follow repository tooling. Two extracted transaction/field-order
  functions retain local cognitive-complexity exceptions. The optional Annex K
  API-name heuristic is disabled for portable C, not analyzer bounds/null checks.
- Removed the experimental compression-timing hook. Collision injection is only
  compiled into a separate test library.
- Vendor symbol namespace changes from `ddpa_` to `ddc_profile_private_`, including
  a private compile-definition map for MSVC-emitted rapidhash inline helpers.
- Focused tests are ported, with extra seven-column/order/reset and accepted
  partial-sink-output/retry checks. C/C++ examples check source consumption.
- Stack keys use generation-local location wire IDs and cache packed protobuf
  bytes when they fit within the space saved by the smaller key. The public
  `DDC_PROFILE_MAX_STACK_DEPTH` limit is 256; longer inputs return LIMIT without
  truncation.
- Automatic string aging, eviction and compaction are removed. Reset retains all
  cached strings; `ddc_profile_clear_strings` explicitly releases string storage
  at an empty generation boundary without recreating the instance or workspace.

Aggregation semantics, non-string retention thresholds, workspace sizing,
compression settings, streaming buffers and protobuf wire-field order are unchanged.

## Private third-party code

All production vendor files were copied from that dd-win-prof commit. Its upstream
pin is DataDog/dd-trace-rb `a86f6905b5b420177228cd7f7852636c22e0e6cd`,
`ext/datadog_profiling_native_extension/miteruby/`:

| Files under `profiling/` | Upstream path/version | License |
| --- | --- | --- |
| `vendor/verstable.h` | `hashtable/verstable.h`, 2.2.1 | MIT |
| `vendor/rapidhash.h` | `hashtable/rapidhash.h`, V3 | MIT |
| `vendor/pb{,_common,_encode}.{h,c}` (existing files) | `pprof/`, nanopb 0.4.9.2 | zlib |
| `vendor/zstd.c` | `pprof/zstd.c`, Zstd 1.5.7 amalgamation | BSD-3-Clause |
| `vendor/zstd.h` | embedded zstd_errors.h/zstd.h sections from that amalgamation | BSD-3-Clause |
| `schema/profile.proto` | dd-win-prof `src/integration-tests/profile.proto`, Google pprof | Apache-2.0 |

Inherited modifications: nanopb callback streaming is enabled, dynamic allocation
is disabled; the Zstd amalgamation restricts compression strategies to level 1,
excludes threading/assembly, and supports static-workspace streaming. External
nanopb/Zstd symbols are mechanically prefixed; embedded component notices remain.
There is no vendor decoder, Ruby runtime/GC code, iOS source or Rust binary.
`vendor/symbols.cmake` maps original names privately, including helpers that may
be emitted by MSVC. Public includes do not expose these headers.

`licenses/` retains the five third-party license texts and the inherited
dd-trace-rb license and NOTICE. Zstd's BSD license comes from upstream
`tools/zstd-update/LICENSE`. Root `LICENSE-3rdparty.csv` inventories the third-party
components; dd-trace-rb is the snapshot origin recorded above, not an additional
third-party component.
Source consumers distributing binaries must retain applicable notices; no install
or packaging rules are imposed by this feature.

## Test-only dependencies

Independent decoder: system libzstd >= 1.5.5, otherwise upstream Zstd 1.5.7:
`https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz`,
SHA256 `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3`.
The fetched directory is excluded from install artifacts. Only explicit test
configuration fetches or links it. Correctness tests use a separately implemented
protobuf wire decoder. Optional symbol checks use Python's standard library.
