# Profiling

Sample aggregation and pprof output.

## Build and use

Link the CMake target and include `ddc/profiling.h` from C or C++:

```cmake
add_subdirectory(path/to/libdd-c/profiling libdd-c-profiling)
target_link_libraries(my_sdk PRIVATE ddc::profiling)
```

The target includes its private dependencies. Link it rather than the archive
alone. To build through the repository root, enable `DDC_BUILD_PROFILING`.

The [C example](examples/profile.c) writes a profile to a file. The
[C++ example](examples/profile.cpp) collects the output in an owned buffer.
Build and run them from the repository root:

```sh
cmake -S profiling/examples -B /tmp/ddc-consumer -DDDC_SOURCE_DIR="$PWD"
cmake --build /tmp/ddc-consumer
/tmp/ddc-consumer/ddc_profile_example_c /tmp/example.pprof.zst
/tmp/ddc-consumer/ddc_profile_example_cpp
```

## Record a profile

1. **Create** a profile with `ddc_profile_create`. Supply the sample types and
   units in the same order as the values you will record. Configuration is copied.
   Pprof `period_type` and `period` are intentionally not emitted.
2. **Intern metadata**: strings, mappings, functions, locations, stacks and labels.
   Keep their IDs for subsequent calls. Stacks are leaf-first, with at most
   `DDC_PROFILE_MAX_STACK_DEPTH` (256) frames. Intern empty stacks and label sets
   too; zero is not a valid stack, label-set or label key ID.
3. **Record** with `ddc_profile_record`, passing one signed 64-bit value per sample
   type. Without a timestamp, matching stacks and ordered labels aggregate with
   saturating sums. With a timestamp, each call remains a separate sample, even
   when timestamps are equal or zero. Timestamps are Unix nanoseconds and appear
   as the numeric `end_timestamp_ns` label.
4. **Serialize** with `ddc_profile_serialize`, giving the profile's start and end
   times in Unix nanoseconds and a byte sink. The end must not precede the start,
   and the duration must fit in `int64_t`. Output is one Zstandard-compressed
   pprof frame.
5. **Reset** with `ddc_profile_reset` to start the next profile. Reintern metadata:
   all IDs become invalid. Value types and reusable working storage are
   retained. Call `ddc_profile_destroy` when finished.

IDs belong to one instance and one reset generation. Do not share them across
instances. Label order matters for both interning and aggregation; reversing
labels creates a different key. A location supports one function and line.
See the [public header](include/ddc/profiling.h) for the API declarations.

### Strings

String inputs use `ddc_profile_string_view`, a `{ptr, len}` pair. Retained inputs
are copied. Strings need not be NUL-terminated; embedded NUL bytes are preserved.
Strings are validated as UTF-8 (invalid UTF-8 returns `DDC_PROFILE_INVALID`);
use `{NULL, 0}` for an empty string.

For C strings, the optional `ddc/profiling_helpers.h` provides
`ddc_profile_string_view_from_cstr`:

```c
status = ddc_profile_intern_string(
    profile, ddc_profile_string_view_from_cstr("worker"), &name);
```

The helper requires a non-NULL, NUL-terminated string. It calls `strlen` and
returns a borrowed view without allocating. It also works for constructor
sample type and unit fields.

### Reuse and retained memory

Intern metadata once per generation and reuse IDs when recording samples.
Recording with sufficient observation and aggregation-table capacity performs
no allocation. Interning and capacity growth can allocate.

Reset retains string contents for reuse across profiles. They remain cached
until explicitly cleared or the instance is destroyed.
For example, an SDK can choose to clear retained strings every N profiles:

```c
status = ddc_profile_reset(profile);
if (status == DDC_PROFILE_OK && clear_retained_strings)
  status = ddc_profile_clear_strings(profile);
/* Check status, then reintern metadata for the next profile. */
```

Clear strings immediately after create or reset, before interning metadata or
serializing. Clearing a nonempty generation returns `DDC_PROFILE_INVALID`
without changes. It releases string storage, not configuration or the compression
workspace. Reset and string clearing allocate nothing.

Choose a clearing schedule for high-cardinality workloads. Clearing every N
profiles limits retention age, not peak memory, and subsequent string misses
allocate again.

### Output and failures

The sink borrows each chunk only during its callback. Copy it into caller-owned
storage or write it directly to a destination. Returning any non-OK status aborts
serialization with `DDC_PROFILE_OUTPUT`.

On failure, discard the entire output, including chunks already accepted by the
sink. Serialization does not consume samples: retry from the beginning without
resetting the profile. Serialization can allocate working storage.

All operations except destroy return `ddc_profile_status`. Check it before using
an output ID. Allocation failures return `DDC_PROFILE_NOMEM`; representation or
stack-depth limits return `DDC_PROFILE_LIMIT`, without truncation. A failed record
leaves observations and sums unchanged, though capacity may have grown.

### Ownership and concurrency

Use the default allocator by passing NULL, or supply both allocation and free
callbacks. The allocator descriptor is copied; its callbacks and context must
outlive the profile. Allocations must be malloc-aligned, and free receives the
original requested size. Destroy library objects through the API. Output storage
belongs to the caller.

Externally synchronize each instance, including destruction. Sink and allocator
callbacks must not reenter that instance. C++ callbacks must catch exceptions
before returning through C. Separate instances may run concurrently.

## Build the tests

Run from the repository root with independent system libzstd >= 1.5.5 available
through pkg-config:

```sh
cmake -S . -B /tmp/ddc-test -DCMAKE_BUILD_TYPE=Release \
  -DDDC_PROFILING_BUILD_TESTS=ON -DDDC_PROFILING_BUILD_EXAMPLES=ON
cmake --build /tmp/ddc-test -j4
ctest --test-dir /tmp/ddc-test --output-on-failure --timeout 60
```

Alternatively, pass local upstream Zstd sources with
`-DDDC_PROFILING_TEST_ZSTD_SOURCE_DIR=/path/to/zstd-1.5.7`.
Configure, build and tests do not download dependencies. Tests and examples are
optional and default off. Python 3 enables symbol checks; it is not needed by
the library.

For independent pprof consumer checks, enable
`DDC_PROFILING_BUILD_CONSUMER_TESTS`. See the [consumer test guide](tests/consumer/README.md)
for explicit Go/cache provisioning, coverage, historical negative controls and
the separate pprof rewrite limitation. Go is not required by ordinary builds.

For sanitizers, follow the [platform guidance](../tests/sanitizers/README.md).
On macOS use `-DDDC_SANITIZERS=undefined` in a fresh build directory.

## Fuzzing

Opt-in libFuzzer targets (`ddc_profiling_fuzz_api` and
`ddc_profiling_fuzz_api_collisions`) require Clang and compose with
`DDC_SANITIZERS`:

```sh
cmake -S . -B /tmp/ddc-fuzz -DCMAKE_C_COMPILER=clang \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DDDC_PROFILING_BUILD_FUZZERS=ON -DDDC_SANITIZERS=address,undefined
cmake --build /tmp/ddc-fuzz -j4
python3 profiling/tests/fuzz/generate_corpus.py --output /tmp/ddc-fuzz/seed-corpus
mkdir -p /tmp/ddc-fuzz/corpus
/tmp/ddc-fuzz/profiling/ddc_profiling_fuzz_api \
  /tmp/ddc-fuzz/corpus /tmp/ddc-fuzz/seed-corpus \
  -max_total_time=60 -max_len=4096 -rss_limit_mb=2048
```

To replay a single input or a corpus downloaded from CI artifacts:

```sh
/tmp/ddc-fuzz/profiling/ddc_profiling_fuzz_api /path/to/corpus_or_input
```

When independent `libzstd` (>= 1.4.0 via pkg-config or
`DDC_PROFILING_TEST_ZSTD_SOURCE_DIR`) is available, every successful
`ddc_profile_serialize` output is decompressed and checked for valid pprof
protobuf wire framing.

See [architecture.md](architecture.md) for design constraints, and the
[dependency policy](../DEPENDENCIES.md) for third-party notices and maintenance.
