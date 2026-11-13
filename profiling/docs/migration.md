# Future dd-win-prof migration

Sketch only. No dd-win-prof or SDK files are changed by this extraction.
Reference adapter: dd-win-prof `86dd462ebad979855ac7119017a813fe9748f9ad`,
`src/dd-win-prof/{PprofAggregator,ProfileExporter}.{h,cpp}`.

1. Consume `libdd-c/profiling` from source and link `ddc::profiling` instead of
   the experimental `profile_aggregation` target. Remove the old engine from that
   build rather than retaining two implementations. Keep Windows sampling,
   symbolication, callback/lifecycle code, C++ adapters and transport in dd-win-prof.
2. `PprofAggregator`: include `ddc/profiling.h`, replace `pa_profile`/`pa_id`/
   statuses/functions with `ddc_profile`/`ddc_profile_id`/`ddc_profile_*`.
   Map `pa_value_type_view` and `pa_create_with_types` directly to
   `ddc_profile_value_type` and `ddc_profile_create`. Existing string spans map
   without temporary NUL termination. Supply the intended period explicitly in
   the first sample column's unit, rather than importing a Windows default.
3. `ProfileExporter` retains resolved-frame-to-mapping/function/location/label
   translation. Keep metadata IDs in generation-local caches, reuse interned
   stack and label-set IDs for repeated samples, and clear every ID cache on
   successful reset. Persist reusable source metadata if useful, not old IDs.
   No arena/hash/compressor internals are exposed or required.
4. Preserve the distinction between timestamp absent and timestamp present at
   epoch zero. The experimental C++ `AddSample` currently uses `timestamp != 0`;
   that adapter convention cannot express the C engine's explicit epoch-zero
   case. Decide at the capture/adapter boundary how to carry presence; do not
   change core aggregation or infer absence from the numeric value.
5. Keep the existing vector sink or write into the exporter's owned destination
   directly. Catch C++ exceptions in the sink. Clear all partial output on any
   failure and retain the profile for retry. Once encoding succeeds, reset commits
   one logical export cycle. Preserve the adapter's existing failure behavior
   and establish separately whether transport retries own bytes or retain core
   data. HTTP status must not accidentally advance/reset core generations twice.
6. Retain `ProfileEncodingApi`'s lifecycle failure seam with the renamed C entry
   points. Run dd-win-prof lifecycle/callback tests, decoded-profile comparisons,
   allocator/CRT checks and its real Windows capture/export path before removing
   the experimental package. Validate the source-consumed SDK separately. This
   repository's examples are not evidence of an executed dd-win-prof migration.

## Follow-ups, separate from extraction

- **Retention policy:** measure large unique-stack spikes and several subsequent
  small export cycles on relevant SDK workloads. Separate entries/observation
  capacity, metadata arenas, string payload/cache buckets and allocator/process
  retention. The current delayed demand-history policy deliberately remains.
- **Compression:** independently measure serializer work versus Zstd work,
  workspace, 16 KiB staging, compression ratio and caller output growth. Compare
  settings/buffers only in a separate benchmarked change. No uncompressed-profile
  buffer exists here to remove.
- **Windows validation:** MSVC x64 Release, COFF namespace checks, standalone
  consumers, failure suites and an independently decoded fixture now pass. Arm64,
  Windows sanitizers and real consumer allocator/CRT/capture integration still
  need validation. See the extraction report for executed coverage.
- **Platform coverage:** musl and Linux arm64 remain to be exercised. Keep big-endian
  and 32-bit targets unclaimed until tested; this extraction targets the requested
  x64/arm64 SDK environments.
- **Mac sanitizer environment:** sanitizer executables currently time out even for
  an empty test program; diagnose the host runtime separately. Linux sanitizer
  coverage is recorded in the extraction report.
- If consumers need inline frames or more pprof fields, extend the narrow metadata
  model deliberately with independent decoding tests rather than claiming general
  pprof coverage now.
