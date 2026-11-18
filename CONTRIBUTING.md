<!--
Unless explicitly stated otherwise all files in this repository are licensed under the Apache License, Version 2.0.
This product includes software developed at Datadog (https://www.datadoghq.com/). Copyright 2026-Present Datadog, Inc.
-->

# Contributing

`libdd-c` provides shared functionality that Datadog SDKs consume from source.
Explain how you validated the change. Highlight API/ABI changes, new dependencies,
and allocation or performance impact.

## Formatting and static analysis

Run the checks with the pinned toolchain image (requires Docker):

```sh
./ci/check-format.sh
```

Python uses Ruff 0.17.5 with repository-wide rules in `pyproject.toml`:

```sh
uvx ruff==0.17.5 check .
uvx ruff==0.17.5 format --check .
```

An installed matching `ruff` runs the same commands without `uvx`.
CI uses Ruff preinstalled in the shared toolchain image, without installing
packages during lint jobs. After changing `ci/Dockerfile`, use `build-ci-image`
to build and sign the image, then update `CI_IMAGE` to the signed digest printed
by that job. A successful local Docker pull does not validate runner signatures.

Dependency integrity and Python tooling tests run through CTest.
See [private dependency checks](vendor/README.md) and
[dependency policy](DEPENDENCIES.md) for vendoring and upgrade requirements.

## Portability

When adding or changing code, consider the environments SDKs may target:

- Linux, Windows, and macOS.
- x64 and arm64.
- Both glibc and musl on Linux.

These are guidelines. Consider which targets are relevant to the feature you are adding.

## Independently consumable features

SDKs will not necessarily consume the entire library. Keep features decoupled
so consumers can build and use only what they need. Avoid introducing unrelated
dependencies or requiring one feature to initialize another without a clear need.

## Licensing

Contributions are licensed under the [Apache License, Version 2.0](LICENSE),
unless explicitly stated otherwise. When adding third-party code or dependencies,
check license compatibility, update [LICENSE-3rdparty.csv](LICENSE-3rdparty.csv),
and retain required license texts and notices.
