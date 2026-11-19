# Profiling extraction provenance

First-party engine and tests: DataDog/dd-win-prof, exact commit
`86dd462ebad979855ac7119017a813fe9748f9ad` (PR #94),
`packages/profile-aggregation/{src,include,tests}`. Apache-2.0,
Copyright 2026 Datadog, Inc. No code was taken from dd-win-prof main.

## Intentional changes

- Public header `ddc/profiling.h`, opaque `ddc_profile` and `ddc_profile_*`
  symbols replace `profile_aggregation.h`, `pa_profile` and `pa_*`.
- One length-aware constructor replaces the legacy and sized constructors.
  String interning and type/unit definitions take `ddc_profile_string_view`.
  Optional header-only `ddc_profile_string_view_from_cstr` provides explicit
  `strlen` conversion without adding an exported operation.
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

The engine links the repository's `ddc_private_dependencies` target, introduced
by [PR #10](https://github.com/DataDog/libdd-c/pull/10), rather than importing the
old dependency copies from dd-win-prof. The current sources, including nanopb
0.4.9.3, are documented in [`vendor/README.md`](../../vendor/README.md), with exact
pins, configuration and checksums in [`vendor/manifest.json`](../../vendor/manifest.json).
The profile component does not modify those sources or their inventory.

The earlier dd-win-prof dependency snapshot originated from dd-trace-rb
`a86f6905b5b420177228cd7f7852636c22e0e6cd`. That history is not the source pin for
the current private dependency target. No Ruby runtime/GC code, copied pprof
schema, iOS source or Rust binary is included in this component.

Private include paths and the shared `vendor/symbols.cmake` mapping isolate the
engine's dependency references. Symbol checks audit both the engine and private
dependency archives. Public includes do not expose vendor headers.

Applicable dependency notices and license texts remain in the repository root
and `vendor/licenses/`; follow the [dependency policy](../../DEPENDENCIES.md).
Source consumers distributing binaries must retain applicable notices. No install
or packaging rules are imposed by this feature.

## Test-only dependencies

An independent decoder is required: system libzstd >= 1.5.5 through pkg-config,
or local upstream Zstd sources supplied using
`DDC_PROFILING_TEST_ZSTD_SOURCE_DIR`. Configure and build do not download it.
Correctness tests use a separately implemented protobuf wire decoder. Optional
symbol checks use Python's standard library.
