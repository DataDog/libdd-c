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
interned before recording. Observations reference IDs rather than copying that
metadata on every call. With sufficient capacity and preinterned IDs, recording
requires neither allocation nor compression. Interning and storage growth remain
allocation points; interning more than eight labels also needs scratch storage.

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

Stack interning validates location IDs and converts them to 32-bit wire IDs for
the current generation. This reduces key storage compared with keeping 64-bit
public IDs. Packed protobuf bytes are cached only when they fit within that
saving. Otherwise serialization encodes the compact key directly. Both paths
produce the same wire representation.

Mapping entries accumulate flags for function names, filenames and line numbers
from successfully interned locations. These describe information present, not
completeness across all locations. Google's local symbolizer skips mappings with
any of these flags unless forced, preserving supplied symbols but also leaving
missing symbols in partially symbolized mappings unresolved.

Caching moves repeated encoding work into stack interning. It can help reused
stacks while adding work for stacks that are never serialized. It is not a
universal ingestion-speed improvement.

The 256-frame limit bounds the local validation buffer. Longer stacks are rejected
without truncation or changing the output ID.

## Reuse without hiding string reclamation policy

Profile configuration is copied and survives reset. Metadata payloads and strings
use separate arenas so generation-local metadata can be reset while string bytes
remain reusable. Entry arrays, observations, hash tables and the compression
workspace are owned by the instance.

String storage has no automatic aging or eviction. The caller knows when reuse
is worth the retained memory and explicitly clears it at an empty generation
boundary. Clearing a populated generation is rejected before mutation. Reset and
clearing do not allocate; string clearing leaves the configuration and compression
workspace intact.

Non-string capacity has a separate reset policy based on recent demand and
successful output. It retains normal working capacity and releases excessive
spare capacity after spikes. Neither that policy nor streaming output provides a
hard total-memory bound. Observations accumulate until reset, and string storage
can keep growing across resets until explicit clearing or destruction.

## Streaming and deterministic output

The serializer writes protobuf fields through nanopb's low-level encoding API.
A sizing pass computes submessage lengths without assembling a complete
uncompressed profile. Protobuf bytes flow through 16 KiB input staging and
16 KiB compressed-output staging on the serializer's stack into a synchronous
sink. The instance reuses its Zstd workspace across exports.

This avoids buffering a second complete profile inside the library. It does not
remove the cost of observations, metadata, retained capacity or caller-owned
output. Callers must also account for the serializer's stack space.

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

## Failure and ownership boundaries

A failed record must not partially commit an observation or update its sums.
Capacity growth may survive a failed operation. Serialization is non-consuming,
but can intern metadata or allocate caches and workspace; it is not a read-only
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
