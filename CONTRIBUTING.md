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
