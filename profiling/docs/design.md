# Profiling API and ownership

Status: extraction design, implemented by this change. Source: dd-win-prof
`86dd462ebad979855ac7119017a813fe9748f9ad`, `packages/profile-aggregation`.

## Boundary

One independently buildable C11 static target, `ddc_profiling`, with alias
`ddc::profiling`. Public header: `ddc/profiling.h`. All public symbols use
`ddc_profile_`, not libdatadog's `ddog_prof_`. No transport, sampler,
symbolication, C++ wrapper, Rust dependency, initialization or global state.
Private pinned hashing, table, nanopb encoder and Zstd code remain private.
Keep the existing engine and streaming algorithm rather than a second engine
or a whole-profile protobuf representation.

## Data and ownership

`ddc_profile` is opaque. `ddc_profile_create` accepts one ordered array of
length-aware UTF-8 type/unit pairs (embedded NUL is data), a nonnegative period
in the first column's unit, and an optional allocator. There is no default
Windows period. Configuration is copied and preserved across reset.

Metadata is interned explicitly: strings, mappings, functions, locations,
leaf-first stacks and ordered label sets. Stacks are limited to
`DDC_PROFILE_MAX_STACK_DEPTH` (256) frames; longer requests return LIMIT without
truncation. A location supports one function/line, not arbitrary inline frames. Numeric labels preserve zero and optional units.
Intern once and retain IDs for repeated recording. Inputs are borrowed only for
the call and successful intern/record operations retain their own copies.
IDs are scoped to the instance and generation. Zero is absent/empty metadata,
not a stack/label-set ID; empty sets must be interned. Reset invalidates every ID.
IDs from another instance must never be supplied; they are not globally unique.

All library allocations use the copied allocator callbacks, or library-local
malloc/free when omitted. Callbacks must return malloc-aligned memory and remain
valid until destroy. Free receives the original requested size. Callers never
free library storage, so cross-CRT deallocation does not cross the boundary.
Output belongs entirely to the sink caller. Destroy accepts NULL.

Instances are externally synchronized, including destroy. Sink and allocator
callbacks must not reenter the same instance. Independent instances may run in
parallel. No vendor types or headers are part of the public interface.

## Recording, output and failure

Record takes exact ordered values and an explicit timestamp-presence flag.
Present timestamps, including Unix epoch zero, always append distinct records.
Absent timestamps sum matching stack and ordered labels with saturating int64
arithmetic. Failed recording changes no observations or sums; capacity may grow.
Non-OK status distinguishes invalid arguments, allocation, sink, compression and
representational limits. Output IDs are valid only on success. Create sets its
output to NULL on failure when the output pointer is valid.

Serialize takes signed Unix-nanosecond start/end times with nonnegative,
int64-representable duration. Timestamped records encode `end_timestamp_ns` as a
numeric label. It writes one Zstd-compressed pprof frame through synchronous
borrowed byte chunks. No entire uncompressed buffer or library-owned compressed
output is created. The existing 16 KiB input and output staging buffers and
reusable static compression workspace are unchanged. A sink can write directly
to a file or append to its own output buffer without a second library copy.
Any non-OK sink result becomes OUTPUT. Discard the entire partial output on
any serialization failure and retry from the start. Serialization is
non-consuming, but may allocate/intern configuration strings. Stack lengths and
eligible packed location-ID payloads are prepared during interning.

A successful serialization marks a pending completed export. Reset is the logical
commit point, independent of HTTP delivery: it empties data and advances the
export clock at most once if any serialization succeeded since the preceding
reset. Failed-only output, failed retries and repeated successful serializations
do not add cycles. A successful output followed by failure still commits one
cycle on reset. Callers requiring delivery-based retry must retain the profile
and defer reset, or own the successful bytes themselves.

## Memory policy and extraction changes

Retain existing storage floors, three-unused-completed-export string eviction,
indirect metadata retention, demand history and failure-safe spike recovery.
Reset allocates nothing and preserves configuration/workspace. Destroy frees
all storage. Streaming output does not bound metadata or observation memory.
No warmed-path per-record allocation when capacity and interned metadata suffice.

Intentional changes: one length-aware constructor replaces legacy NUL-terminated
and sized constructors; public namespace/header/build names change. Test-only
collision variants stay outside production. No memory/compression policy change.
Measure ingestion, complete serialize/reset/output-free lifecycle, requested core
bytes, caller output and process memory separately. Retention and compression
optimizations require separate evidence and follow-up changes. The subsequent
[encoded-stack optimization](encoded-stacks.md) documents its representation,
new depth limit, measurements and unfavorable cases.
