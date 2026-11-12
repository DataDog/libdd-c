<!--
Unless explicitly stated otherwise all files in this repository are licensed under the Apache License, Version 2.0.
This product includes software developed at Datadog (https://www.datadoghq.com/). Copyright 2026-Present Datadog, Inc.
-->

# Contributing

`libdd-c` provides shared functionality that Datadog SDKs consume from source.
Explain how you validated the change. Highlight API/ABI changes, new dependencies,
and allocation or performance impact.

## Formatting and static analysis

Use the LLVM version defined by `LLVM_VERSION` in [.gitlab-ci.yml](.gitlab-ci.yml).
The formatting style follows [dd-sdk-cpp](https://github.com/DataDog/dd-sdk-cpp/tree/develop).
The configuration files in this repository define the formatting and analysis rules.

Format changed C sources and headers:

```sh
clang-format -i path/to/file.c path/to/file.h
```

Check formatting without modifying files:

```sh
clang-format --dry-run --Werror path/to/file.c path/to/file.h
```

GitLab builds and signs the toolchain image from [ci/Dockerfile](ci/Dockerfile)
before running the formatting check. The image includes Clang, clang-format,
clang-tidy, LLVM tools, and the sanitizer runtime. Image building and checks use
the same GitLab pipeline.

CI validates the clang-tidy configuration. Once a build provides
`compile_commands.json`, run analysis with that build's compiler flags:

```sh
clang-tidy -p path/to/build path/to/file.c
```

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
