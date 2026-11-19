# libdd-c

A shared C library for functionality common to Datadog SDKs.
SDKs will consume the library from source and build it as part of their own builds.

The optional [profiling component](profiling/README.md) provides sample aggregation
and pprof output. Enable `DDC_BUILD_PROFILING` or link `ddc::profiling` through
`add_subdirectory(profiling)`.

[Private dependencies and offline build checks](vendor/README.md) are kept
separate from library features. See the [dependency policy](DEPENDENCIES.md)
for ownership, upgrades and advisory handling.
