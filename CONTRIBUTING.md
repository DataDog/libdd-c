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

## Source-release copies

Keep comments in the repository. For source distributions, export selected files
into a new directory. This requires Python >= 3.9 and Clang 20.1.8, already provided
by the pinned toolchain image. No Python packages or network access are needed:

```sh
python3 -m unittest discover -s tests/source_release
python3 tools/source_release.py --output build/zstd-source \
  vendor/zstd.c vendor/zstd.h vendor/licenses/zstd.txt LICENSE NOTICE
```

Only C `.c`/`.h` files are minified; other files are copied verbatim. Include the
applicable license and notice files explicitly. Preprocessor directives and
comment groups containing copyright, licensing or SPDX markers are retained.
Elsewhere, ordinary comment bodies become empty comments and horizontal whitespace
is compacted. Physical line numbers are preserved; columns change.

Clang's raw lexer checks tokens, macro spacing, directive spellings and line numbers
in C11 and C++17 modes before export. C++-only constructs may be rejected. Changed
tokens or unrecognized lexer output stop the export. Platform branches are not
evaluated. The tests also compile the exported Zstd source and link C and C++
consumers. Publisher checks use Bash, jq and sha256sum in the release image,
without Python. They fake HTTP and token exchange:

```sh
bash tests/source_release/test_publish_source.sh
```

The export preserves relative paths and records input/output hashes and the
LF-normalized recipe hash in `source-manifest.json`. Canonical vendor files,
checksums and generation are unchanged.

## Releases

The repository version lives in the root `VERSION` file (`MAJOR.MINOR.PATCH`)
and is exposed in CMake as `libdd_c_VERSION` / `DDC_VERSION`. See the
[release skill](.agents/skills/release/SKILL.md) for the pre-release checklist.

A push of a protected `vX.Y.Z` tag creates a **draft** GitHub release with
`libdd-c-vX.Y.Z-source.tar.gz` and `SHA256SUMS`. Publish the draft manually after
checking its assets. Prerelease tags and branch pipelines cannot publish releases.

The archive contains the committed Git snapshot, with C sources compacted as
above. It includes licenses, notices, build files and the per-file
`source-manifest.json`. The vendor maintenance manifest still describes canonical
inputs; use `source-manifest.json` for exported-file hashes, not the canonical
vendor integrity check. GitHub's automatic source archives are unmodified tag
snapshots, not the compact source asset.

Packaging is offline and runs on PRs too, using the placeholder version `v0.0.0`.
CI extracts the archive, builds profiling and runs its C/C++ examples. To package
HEAD locally with Clang 20.1.8 on PATH:

```sh
python3 -m tools.package_source --tag v0.0.0 --output build/source-release
```

The packager ignores uncommitted/untracked files and rejects symlinks/submodules.
It normalizes archive paths, modes, owners and timestamps for repeatable output
with the pinned toolchain. `release.json` records the source commit and archive
hash for the publishing job. Packaging requires no GitHub write credentials.

Before the first release:

- Protect `v*` release tags in GitHub (`protect-tags` ruleset), restricting them
  to trusted maintainers. GitLab is a mirror fed from GitHub; `gitlab-admin-worker`
  reconciles branch protections and mirrors tags without configuring GitLab
  protected tags, so tag protection is enforced on GitHub.
- Merge the `libdd-c.gitlab.release.tags` trust policy in `DataDog/.github` after
  security-owner review. It permits only tag-push pipelines from this project's
  CI configuration to request `contents: write` for `libdd-c`.

Publishing uses the same `dd-octo-sts` image and organization-scoped authentication
as libdatadog. Tokens are revoked on exit. The job checks that the GitHub tag and
archive match the pipeline commit before creating a draft. Existing releases are
never overwritten; a failed upload can leave a partial draft for manual cleanup.
No binaries are published.

## Licensing

Contributions are licensed under the [Apache License, Version 2.0](LICENSE),
unless explicitly stated otherwise. When adding third-party code or dependencies,
check license compatibility, update [LICENSE-3rdparty.csv](LICENSE-3rdparty.csv),
and retain required license texts and notices.
