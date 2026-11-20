# Independent pprof consumer tests

The C generator uses only the public profiling API. The Go adapter feeds its
actual `.pprof.zst` files to prof-correctness's `analysis.ReadPprofFile`, then
checks the raw Google pprof model before normalization or aggregation.
Expectations are written from the generator inputs, not captured from output.
Go is test-only; ordinary library builds do not find or invoke it.

Pins:

- prof-correctness: `04c11cf29b89190596a4dfcbfe0e9d1c4fa04ccb` (upstream main),
  module `v1.0.1-0.20261116104717-04c11cf29b89`.
- Google pprof: `v0.0.0-20240528025155-186aa0362fba`, as used by that revision.
- Go >= 1.26; local validation and the prepared CI image use 1.27.3.

## Run

Provision Go and its module cache explicitly, before configuring. This is the
only dependency-download step; use an existing provisioned cache to stay offline:

```sh
(cd profiling/tests/consumer && GO111MODULE=on GOWORK=off GOTOOLCHAIN=local go mod download)
```

From the repository root:

```sh
cmake -S . -B /tmp/ddc-consumer -DCMAKE_BUILD_TYPE=Release \
  -DDDC_PROFILING_BUILD_CONSUMER_TESTS=ON
cmake --build /tmp/ddc-consumer -j4
ctest --test-dir /tmp/ddc-consumer --output-on-failure --no-tests=error --timeout 60
```

Configure/build/test do not fetch dependencies. The adapter build sets
`GOPROXY=off`, `GOSUMDB=off`, `GOTOOLCHAIN=local`, `GOWORK=off` and
`-mod=readonly`. A missing Go executable, old toolchain or incomplete module cache
fails rather than skipping coverage. The existing C suite remains separate;
enable `DDC_PROFILING_BUILD_TESTS` too to run both.

## Coverage and artifacts

Eighteen small fixtures cover labels and mappings across initial creation,
reset/reinterning, and reset/string clearing. Each generation is read after a
first serialization, after interning more strings, and after a sink accepts
partial output and fails. The partial file is discarded before retrying.

- String key missing versus present with empty value; numeric zero with absent,
  empty and nonempty units; signed values; repeated string/numeric keys and units.
  A `case` label keeps equivalent absent/empty-unit cases from aggregating.
- Exact sample counts and ordered value columns/types/units; matching
  untimestamped samples sum; duplicate timestamp zero and nonzero calls stay
  distinct. Missing, empty-string and numeric-zero labels also use one shared
  discriminator to check that their independent sums do not merge. Key presence
  is checked, not just map lookup defaults.
- Absent mappings and mappings with no symbols, name only, file only, line only,
  full and mixed information; unused mappings stay unflagged. Addresses, supplied
  functions/files/lines and mapping-location associations are checked.

Absent and empty numeric-unit text are semantically equivalent. Public IDs and
wire string indices are not compared. A flagged mixed mapping need not be fully
symbolized. Google's default local symbolizer skips partially symbolized flagged
mappings too; these tests check raw flags, not execution of that symbolizer.

Fixtures and the diagnostic rewritten profile remain in
`<build>/profiling/tests/consumer/fixtures`. CTest records assertion paths and
expected/observed values under `<build>/Testing/Temporary`. CI retains both
folders on failure.

## Rewrite limitation

`ddc_consumer_compatibility` gates **direct reading**. The separate
`ddc_consumer_rewrite_diagnostic` logs label differences after pprof parse/write/
parse and retains `rewritten.pprof.gz`; it does not require rewrite compatibility.
With the pinned pprof version, rewriting loses empty string labels and unitless
numeric zeros, including timestamp zero. Observed losses are at samples 1, 2,
3, 7, 8, 9, 13 and 14 of the label fixture. Nonempty units are not invented to hide this.

```sh
ctest --test-dir /tmp/ddc-consumer -V -R rewrite --timeout 60
```

## Historical negative control

The same generator and Go adapter were tested on macOS arm64 against:

| Core | Result |
| --- | --- |
| PR #7 head `b0e48945e99ba85df06c2ec3366c0a5e28d28bb8` | Release: 10/10 CTests with C tests and examples; UBSan: 7/7 with C tests |
| Pre-fix `4e37730228b579860e0865cf6b8c3592666dc7ed` | Adapter exits 1, with 162 assertion failures across the lifecycle variants |

Representative pre-fix failures: empty `key` absent from string labels;
`key: [0]` and `end_timestamp_ns: [0]` absent from numeric labels; mapping flags
`[false false false]` instead of `[true false false]` (name-only),
`[false true false]` (file-only), or `[false false true]` (line-only).

To reproduce without modifying either core, create a detached pre-fix worktree
and a small out-of-tree CMake harness. Set `suite` to this checkout's absolute
`profiling/tests/consumer` path, and `old` to the detached pre-fix checkout:

```sh
mkdir -p /tmp/ddc-negative-src /tmp/ddc-negative-data
printf '%s\n' \
  'cmake_minimum_required(VERSION 3.21)' \
  'project(negative_control LANGUAGES C)' \
  "add_subdirectory(\"$old/profiling\" profiling)" \
  "add_executable(fixtures \"$suite/generator/fixtures.c\")" \
  'target_link_libraries(fixtures PRIVATE ddc::profiling)' \
  > /tmp/ddc-negative-src/CMakeLists.txt
cmake -S /tmp/ddc-negative-src -B /tmp/ddc-negative -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/ddc-negative -j4
/tmp/ddc-negative/fixtures /tmp/ddc-negative-data
/tmp/ddc-consumer/profiling/tests/consumer/consumer-test \
  -test.v '-test.run=TestConsumer$' -fixtures /tmp/ddc-negative-data \
  > /tmp/ddc-negative.log 2>&1
# Expected exit status: 1. Retain /tmp/ddc-negative.log and the generated fixtures.
```

## CI provisioning required

The `profiling-consumer` job runs in existing GitLab CI. `ci/Dockerfile` now
provisions Go and the pinned module cache at image-build time. Its build context
is the repository root: `docker build -f ci/Dockerfile ... .`.

The currently pinned `CI_IMAGE` predates this tooling. Before enabling the change
in CI, obtain approval to rebuild/publish the existing image, then update
`CI_IMAGE` to its new immutable digest. No image was published for this change;
the new job will fail clearly with the old image rather than silently skip.
