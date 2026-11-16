# Portable profiling core

C11 aggregation and incremental Zstandard-compressed pprof output. No capture,
symbolication, HTTP transport, background threads, global initialization or Rust.

## Consume from source

```cmake
add_subdirectory(path/to/libdd-c/profiling libdd-c-profiling)
target_link_libraries(my_sdk PRIVATE ddc::profiling)
```

Include `ddc/profiling.h` from C or C++. Only the public include directory and C11
feature requirement propagate. Vendor headers/definitions, test dependencies and
compiler options do not. The static target is PIC with hidden ELF/Mach-O
visibility and namespaced vendor symbols. No install rules are added. An SDK
building its own shared API should keep this implementation private.

A complete [C file-sink example](examples/profile.c) and
[C++ owned-output example](examples/profile.cpp) can also be built independently:

```sh
cmake -S profiling/examples -B /tmp/ddc-consumer -DDDC_SOURCE_DIR="$PWD"
cmake --build /tmp/ddc-consumer
/tmp/ddc-consumer/ddc_profile_example_c /tmp/example.pprof.zst
/tmp/ddc-consumer/ddc_profile_example_cpp
```

## API and ownership

[Public header](include/ddc/profiling.h).
All functions return `ddc_profile_status` except destroy.

1. **Create** with a nonempty ordered array of `ddc_profile_value_type`, each
   containing `{ptr,len}` type/unit strings. Valid UTF-8 is required; embedded NUL
   is preserved and `{NULL,0}` is an empty string. Configuration is copied.
   Period is nonnegative and uses the first sample type/unit. Zero is allowed;
   there is no default period or implicit sample-type list.
2. **Intern metadata** once, keep IDs, then record without reinterning everything.
   Strings take explicit byte lengths and are copied, not borrowed long-term.
   Metadata strings are byte-preserving; callers are responsible for their UTF-8
   validity. A mapping contains memory bounds, offset, filename and build ID;
   limit must be at least start. A function contains name/system name/filename
   and start line. A location contains a mapping, address and at most one
   function/line. No inline-frame list, mapping flags, columns or folded markers.
   Stacks are ordered leaf-first location IDs; order and duplicate frames survive.
   Depth is limited to `DDC_PROFILE_MAX_STACK_DEPTH` (256). Longer stacks return
   `DDC_PROFILE_LIMIT` without truncation or changing the output ID.
   Labels are ordered, with string values or int64 numeric values and optional
   string unit. `is_numeric` must be 0 or 1; numeric labels require `str == 0`,
   string labels require `num == 0 && num_unit == 0`. Numeric zero is preserved.
   Empty stacks/label sets must be interned to obtain nonzero IDs.
3. **Record** an exact-length ordered int64 value array, interned stack and labels,
   and `has_timestamp` (0 or 1). With 1, the signed Unix-nanosecond timestamp is a
   numeric `end_timestamp_ns` label, and every call remains distinct, even epoch
   zero or duplicate timestamps. With 0, matching stack plus ordered labels
   aggregate with saturating int64 sums. Failure is atomic for observations and
   sums, although capacity may grow. No allocation on a warmed path with enough
   observation/aggregation-table capacity and preinterned IDs. Metadata interning
   and capacity growth
   are not promised allocation-free; interning more than eight labels uses scratch.
4. **Serialize** with signed Unix-ns start/end and a byte sink. Require end >= start
   and int64-representable duration. Output is one Zstd pprof frame. Bytes are
   borrowed only during each synchronous callback; retain them by copying into
   caller-owned output, or write them directly to a destination. Any non-OK sink
   return maps to `DDC_PROFILE_OUTPUT`. On any failure discard the entire output,
   including accepted earlier chunks; retry from the start. Serialization does
   not consume samples, and may allocate metadata/cache storage. It does not
   promise immutable internal state or constant total profile memory.
5. **Reset** discards observations and invalidates **all** IDs while retaining
   configuration, compression workspace and reusable normal capacity. Reintern
   metadata for the new generation. All string contents remain cached until
   explicitly cleared or the instance is destroyed, regardless of serialization
   success. Reset itself allocates nothing. Generation exhaustion returns LIMIT
   without resetting. Exceptional non-string spare capacity is eventually released.
6. **Clear strings** with `ddc_profile_clear_strings` when the caller chooses to
   reclaim retained string memory. Call after create or reset, before interning
   metadata or serializing. It releases the string table and all string payloads
   without allocating, while preserving configuration, compression workspace and
   other working storage. A NULL instance or current-generation metadata/samples
   returns INVALID without changes. Repeated clearing of an empty instance is OK.
   Subsequent interning creates fresh string storage with the instance's allocator.
7. **Destroy** releases all owned storage. NULL is allowed.

For example, an SDK can choose to clear retained strings every N profiles:

```c
status = ddc_profile_reset(profile);
if (status == DDC_PROFILE_OK && clear_retained_strings)
  status = ddc_profile_clear_strings(profile);
/* Check status, then reintern metadata for the next profile. */
```

String retention is not automatically bounded. High-cardinality workloads should
choose an explicit clearing schedule; a profile-count schedule limits retention
age, not peak bytes. Clearing makes future string misses allocate again but does
not require recreating the profiler or its compression workspace.

IDs are instance/generation-scoped, not globally unique. Wrong-kind and stale
IDs are rejected; cross-instance IDs are forbidden and may numerically alias.
Zero means absent/empty metadata but is not a stack or label-set ID. ID output
arguments are usable only after OK. Create writes NULL on failure when `out`
is valid. NULL pointers are allowed only for zero-length spans, absent optional
allocator and the explicitly documented cases above.

Inputs are borrowed for a call and copied when retained. The allocator is copied,
but its callbacks/context must outlive the instance. Both callbacks are required,
allocations must be malloc-aligned, and free receives the original requested size.
With NULL allocator, allocation and free both stay in the library's CRT. Never
free library objects directly. Output belongs to the caller and never crosses a
library deallocation boundary.

Externally synchronize each instance, including destroy. Sink/allocator callbacks
must not reenter the same instance. C++ callbacks must catch exceptions before
returning through C. Separate instances may run concurrently.

| Status | Meaning |
| --- | --- |
| `DDC_PROFILE_OK` | Operation completed |
| `DDC_PROFILE_INVALID` | Invalid input, count, flags, time range or metadata IDs |
| `DDC_PROFILE_NOMEM` | Allocation failed; retry is allowed |
| `DDC_PROFILE_OUTPUT` | Sink rejected a chunk; discard partial output |
| `DDC_PROFILE_COMPRESSION` | Zstd setup/encoding failure |
| `DDC_PROFILE_LIMIT` | Representation/generation/encoding size limit |

Only current engine metadata is supported. This is not a general pprof builder,
a full libdatadog replacement, or a bounded-memory profile store. Streaming uses
16 KiB protobuf staging plus 16 KiB compressed staging on the serializer's stack
and a reusable instance-owned Zstd workspace. Caller output, profile storage,
retained capacity and process RSS are separate costs.

## Validation

Production options default OFF. Tests alone may fetch the pinned independent
Zstd decoder when system libzstd >= 1.5.5 is unavailable.

```sh
cmake -S . -B /tmp/ddc-test -DCMAKE_BUILD_TYPE=Release \
  -DDDC_PROFILING_BUILD_TESTS=ON -DDDC_PROFILING_BUILD_EXAMPLES=ON
cmake --build /tmp/ddc-test -j4
ctest --test-dir /tmp/ddc-test --output-on-failure
./ci/check-format.sh
```

Tests cover aggregation, timestamp presence, depth/encoding boundaries, forced
collisions, generation reset, allocation failures, output retry, string retention
and explicit clearing.
C and C++ examples check source-consumer compatibility. Python 3 enables symbol
parser tests and the production archive audit (`nm` or MSVC `dumpbin`); it is not
a production dependency.

For sanitizers, use a separate Debug build with matching C/CXX flags
`-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all`,
`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` and
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`. Symbol inventory is skipped for
instrumented archives. See [provenance/licenses](docs/provenance.md) for source
pins and third-party notices.
