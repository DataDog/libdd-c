# libdd-c

A shared C library for functionality common to Datadog SDKs.
SDKs will consume the library from source and build it as part of their own builds.

## Features

- [Profiling](profiling/README.md): portable C11 aggregation and incremental
  Zstandard-compressed pprof serialization, with a length-aware C API. Build this
  feature alone using `add_subdirectory(libdd-c/profiling)` and `ddc::profiling`.
  No capture, symbolication, HTTP transport or Rust dependency.
