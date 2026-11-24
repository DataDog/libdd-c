# Profiling architecture

The core interns profile metadata, aggregates sample values and serializes the
result as compressed pprof. The caller controls the profile lifecycle.

```text
metadata -> interning tables -> generation-scoped IDs
                                     |
values + stack/label IDs -> observations and aggregation table
                                     |
                              protobuf encoding
                                     |
                              Zstd -> byte sink
```

The implementation is in [src/profile_aggregation.c](src/profile_aggregation.c).
The [README](README.md) describes how to use it; this document records the
constraints behind its design.

## Source integration and API boundary

SDKs must be able to build the core as part of their own C or C++ builds.
Production code uses C11, with an opaque profile type and a C API usable from
C++11. Internal layouts and vendor types stay out of public headers so consumers
do not depend on them.

Strings have one canonical, length-aware input type. This preserves explicit
lengths and embedded NUL bytes without hidden scans. The optional C-string helper
performs the scan explicitly and is header-only, adding no binary symbol.

The `ddc::profiling` target links the repository's shared private dependency
target. Vendor headers, compile definitions and instrumentation stay private.
The static libraries use position-independent code and hidden ELF/Mach-O
visibility; vendor symbols are namespaced to coexist with SDK dependencies.

Production dependency sources are checked in. Configure, build and tests must not
download dependencies. Test decoders must be provisioned separately. Exact dependency
pins and notices belong in the [vendor inventory](../vendor/README.md), not in
component-specific copies.

## Separate metadata work from sample recording

Strings, mappings, functions, locations, stacks and ordered label sets are
interned before recording. Observations reference internal indices rather than
copying metadata on every call. With sufficient capacity and preinterned IDs,
recording requires neither allocation nor compression. Interning and storage
growth remain allocation points; interning more than 16 labels also needs
scratch storage. Strings are validated as UTF-8 on cache misses.

Untimestamped samples aggregate by stack and ordered label-set IDs. Value columns
follow the configured sample-type order and use saturating signed 64-bit
arithmetic. Timestamp presence is explicit so epoch zero is not confused with an
absent timestamp. Timestamped calls remain distinct observations.

Hashes select candidates, not identity. Interning checks exact equality, includes
metadata kind in the key and excludes caller structure padding. Stack order,
repeated frames and label order are preserved.

## IDs and bounded stack work

IDs contain a generation and an entry index. Lookups validate the generation and
metadata kind before use. Reset invalidates every ID, even when the corresponding
string bytes remain cached. Generation exhaustion returns an error instead of
wrapping and accepting stale IDs. IDs are not globally unique: callers must never
mix instances, since IDs from different instances can numerically alias.

Stack interning validates location IDs and packs their dense 32-bit wire IDs as
protobuf varints. Those bytes serve both as the exact interning key and as the
serialized stack payload. There is no separate fixed-width copy or optional
encoding cache.

Mapping entries accumulate flags for function names, filenames and line numbers
from successfully interned locations. These describe information present, not
completeness across all locations. Google's local symbolizer skips mappings with
any of these flags unless forced, preserving supplied symbols but also leaving
missing symbols in partially symbolized mappings unresolved.

Every stack interning call packs the input, even when the stack is already
interned. This avoids keeping two copies and encoding the stack for each
observation during output, but adds work on repeated interning calls. It is not a
universal ingestion-speed improvement.

The 256-frame limit bounds the local validation buffer. Longer stacks are rejected
without truncation or changing the output ID.

## Memory reuse and limits

Reset clears recorded samples and reuses allocated storage where possible. It may
free buffers that are much larger than recently needed. Later operations may need
to allocate again.

This cleanup uses the last three collection cycles that had a successful
serialization. Cycles with only failed serialization attempts do not advance that
history, so memory kept after a spike can remain allocated.

Reset does not clear cached strings or free the compression workspace. Strings
remain until explicitly cleared or the instance is destroyed. The workspace
remains until destruction.

**The library does not enforce a total memory limit. SDKs must set their own
limits:**

- Limit how much data is collected in one profile.
- After **x consecutive serialization failures**, stop adding samples to that
  profile. Retry it without adding more samples, or discard it and reset before
  collecting another.
- Choose when to clear cached strings, especially when string values change often.
- To release all memory owned by an instance, destroy it.

Here, **x is chosen and enforced by the SDK**, not by the library.

## Streaming and deterministic output

The serializer encodes protobuf messages directly with inline wire helpers and
compile-time derived worst-case stack buffer bounds. Typical samples (up to 64
value columns and 64 labels) encode in one pass into a stack buffer; larger
samples stream through the same label and field helpers after computing exact
length. Protobuf bytes flow through 16 KiB input staging and 16 KiB
compressed-output staging held alongside the Zstd workspace inside the instance,
then into a synchronous sink. The instance reuses this workspace across exports.

This avoids buffering a second complete profile inside the library and keeps
serializer stack usage bounded (~4 KiB). It does not remove the cost of
observations, metadata, retained capacity or caller-owned output.

Metadata and samples are emitted from insertion-ordered storage, not hash-table
iteration order. Together with fixed encoding order and compression settings,
this makes output reproducible for the same input sequence and dependency
version. Equivalent inputs presented in different orders need not have identical
bytes. Compression uses level 1 and a window log of 17.

Google's pprof reader classifies labels by decoded values rather than tag
presence. When needed, the serializer appends a nonzero empty-string table entry
for empty string labels and the unit of numeric zero labels, including timestamp
zero. This preserves those values without changing public string IDs or assigning
a nonempty unit.

Although pprof defines `period_type` (field 11) and `period` (field 12), a
single profile can carry multiple sample value types with different units and
semantics, making one profile-wide period ambiguous (OpenTelemetry profiles
model sampling periods more cleanly per profile/signal). This core intentionally
omits `period_type` and `period` from both its API and serialized pprof output.

## Failure and ownership boundaries

A failed record must not partially commit an observation or update its sums.
Capacity growth may survive a failed operation. Serialization is non-consuming,
but can intern strings and grow entry and string storage; it is not a read-only
operation on the instance.

A sink can fail after accepting bytes. The library cannot roll back an external
file or buffer, so callers must discard partial output and retry the whole frame.
Samples remain available for that retry.

All owned allocations use one allocator, including private dependency storage
managed by the core. The default allocator allocates and frees in the library's
CRT. Custom allocator callbacks receive the original requested size on free and
must outlive the profile. Caller-owned output never crosses a library free
boundary.

Instances have no internal synchronization. Callers serialize access, callbacks
must not reenter the same instance, and exceptions must not cross the C boundary.

## Validation constraints

Tests exercise exact equality under forced hash collisions, generation and
stack-depth boundaries, allocation failure, partial output and retry, string
retention and clearing, and sample ordering and timestamp semantics. Collision
injection is compiled into a separate test library.

Encoded output is checked with an independent Zstd decoder and a separately
implemented protobuf wire decoder. C and C++ consumers check the source API;
archive symbol checks cover both the core and private dependencies. Sanitizers
instrument production targets as well as test executables without propagating
flags into SDK targets.
