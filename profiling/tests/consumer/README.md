# Independent pprof consumer tests

Generate profiles through the public C API and read them with prof-correctness.
See `consumer_test.go` for the checks. Go is needed only for these opt-in tests.

## Run

Install Go >= 1.26, then download the pinned modules once:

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

Configure, build and test run offline and fail if Go or cached modules are missing.
Add `-DDDC_PROFILING_BUILD_TESTS=ON` to include the existing C tests.
CI provisions Go through `ci/Dockerfile` and downloads modules in the `profiling-consumer` job.

## Results

Fixtures remain in `<build>/profiling/tests/consumer/fixtures`; test logs are in
`<build>/Testing/Temporary`. CI retains both directories.

`ddc_consumer_compatibility` gates direct reading. The separate
`ddc_consumer_rewrite_diagnostic` reports, but does not fail on, empty-string and
unitless-zero labels lost by the pinned Google pprof writer during rewriting:

```sh
ctest --test-dir /tmp/ddc-consumer -V -R rewrite --timeout 60
```
