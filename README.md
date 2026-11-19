# libdd-c

A shared C library for functionality common to Datadog SDKs.
SDKs will consume the library from source and build it as part of their own builds.

The optional [profiling core](profiling/README.md) provides C11 aggregation and
streaming compressed pprof output. Enable `DDC_BUILD_PROFILING` or consume its
`ddc::profiling` target through `add_subdirectory(profiling)`.

[Private dependencies and offline build checks](vendor/README.md) are kept
separate from library features. See the [dependency policy](DEPENDENCIES.md)
for ownership, upgrades and advisory handling.
