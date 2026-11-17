# Private dependencies

The initial import contains only dependencies from libdd-c PR #7 at
`1efe5ea5be96c36bf90906a1d2efcb20e1742261`, not its profiling implementation,
public headers, schema, benchmarks or decoder. Nanopb has since been upgraded
directly from upstream as described below. Other C/header files, licenses,
`.clang-format` and `symbols.cmake` remain unchanged copies from that reference.
`maintenance/zstd-in.c` is an unchanged copy from the pinned dd-trace-rb source.
`manifest.json` records every imported file's SHA256 and immutable source URL,
direct upstream inputs/checksums, and the intermediate dd-win-prof/dd-trace-rb pins.
Checksums establish byte identity, not trustworthiness or absence of vulnerabilities.

## Upstream versus local changes

| Dependency | Upstream pin | Retained local changes |
| --- | --- | --- |
| Verstable 2.2.1 | `JacksonAllan/Verstable@dd83033fb72736a1d2332e43b84b7794b5d19635` | None. License retained in header and extracted in `licenses/verstable.txt`. |
| rapidhash V3 | `Nicoshev/rapidhash@bc4b4baa48a15ff52ff4725e1ccdcda62815221c` | CRLF normalized to LF; otherwise unchanged. Private compile-time symbol mapping also covers MSVC-emitted inline helpers. |
| nanopb 0.4.9.3 | `nanopb/nanopb@93550bb52a6216a7396d0a168a42b3a88223d811` | Only common/encode files. `pb.h` forces allocation off and retains custom streams. Function identifiers are prefixed `ddc_profile_private_`, including occurrences in comments. Actual include filenames remain unchanged. No generator or decoder. |
| Zstandard 1.5.7 | Release archive, SHA256 `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3` | Constrained amalgamation and private symbol prefixing. `zstd.h` extracts the embedded error/public header sections, preserving the reference's markers and whitespace. BSD-3-Clause selected from upstream's dual license. |

### Nanopb 0.4.9.3 upgrade provenance

The stable LTS patch release is listed on the [maintainer download page](https://jpa.kapsi.fi/nanopb/download/)
with release date 2026-11-11. The annotated tag `nanopb-0.4.9.3`
(`bd0de7eeb45290fa522bf18e61fc4b2ae72757fc`) resolves to the commit above;
the tag and commit are unsigned. All five source inputs and `LICENSE.txt` from
that immutable GitHub commit were independently compared with the
[maintainer release archive](https://jpa.kapsi.fi/nanopb/download/nanopb-0.4.9.3.tar.gz),
SHA256 `3dcfe9e47b7ae5f5e567ca8df7a5d1c8e43996898ad20c7ef9f61c4054b2d250`.
The Zlib license, copyright and embedded alteration notices are unchanged.

Only `pb.h` changes bytes: upstream updates the version, documents the newly
opt-in unsafe decoder callbacks, and ensures `PB_BYTES_ARRAY_T_ALLOCSIZE` is at
least the struct size. Common/encoder sources and the private symbol map are
unchanged. No decoder or generator is imported. The existing reproduction recipe
in `tools/dependencies.py` applies unchanged; the commands below verify the new
inputs and reapply the inherited configuration and identifier substitutions.

The upstream changelog lists decoder/security fixes. Advisory metadata for
GHSA-fmpg-qc28-5x4x still lists `>= 0.4.9.2` as affected without a patched version,
despite the 0.4.9.3 changelog. Do not infer a clean security result from this bump:
this build excludes `pb_decode.c` and forces allocation off, but scanner coverage
and owning-team/security review remain necessary before publishing an upgrade.

Zstd's customized input is `maintenance/zstd-in.c`, from
`DataDog/dd-trace-rb@a86f6905b5b420177228cd7f7852636c22e0e6cd:tools/zstd-update/zstd-in.c`.
It disables threading, assembly, legacy support, tracing and strategies other than
fast compression. It rejects internal dynamic allocations; callers supply static
workspace. Its inherited comment saying threading is enabled is stale. The input
includes compression/common sources only; header declarations do not imply that a
decoder is built. The full public header is retained for source compatibility,
not exported by this repository.

`symbols.cmake` is inherited Datadog build metadata, not upstream code. It maps
additional emitted symbols at compile time. It was generated from external
symbol definitions (`nm -gU` in the reference); upgrades must review this map
against the actual archive on each supported toolchain.

New Datadog-authored files are `CMakeLists.txt`, this document, `manifest.json`,
and the checks/tests/policy outside this directory. The inherited namespace
mentions profiling for compatibility with the source snapshot; no profiling API
or implementation is imported.

## Offline build and checks

Requires CMake >= 3.21, a C11 compiler and, for checks/tests, Python >= 3.9.
Run from the repository root:

```sh
python3 tools/dependencies.py check
cmake -S . -B build/vendor -DDDC_BUILD_VENDOR_TESTS=ON
cmake --build build/vendor --config Release
ctest --test-dir build/vendor -C Release --output-on-failure
```

The private static target has no exported include directories, install rules or
public alias. Neither configure nor build fetches dependencies, including tests.
The smoke test instantiates the hash table, hashes a key, encodes a protobuf
varint and compresses a frame using caller-owned Zstd workspace. It does not
validate profile semantics or independently decode Zstd output.
For supported sanitizer validation, repeat in a separate build directory with
`-DDDC_SANITIZERS=address,undefined` using the infrastructure merged in PR #8.
Windows ASan remains separate in PR #9.

## Source verification and reproduction

Only the explicit `fetch` maintenance command uses the network. It downloads
immutable inputs listed in `manifest.json` and rejects checksum mismatches.
Human review must establish the authenticity of new pins/checksums from upstream;
changing both a file and its checksum is not verification.

```sh
python3 tools/dependencies.py fetch --cache /tmp/libdd-c-upstream
python3 tools/dependencies.py reproduce --cache /tmp/libdd-c-upstream
```

`reproduce` is offline and verifies cached input checksums, reapplies the nanopb
configuration and identifier substitutions, regenerates Zstd with its pinned
`combine.py`, extracts its header, and compares the resulting bytes and licenses.
It does not modify the checkout. Zstd generation runs from the release archive's
`build/single_file_libs` directory:

```sh
python3 combine.py -r ../../lib -x legacy/zstd_legacy.h \
  -o /tmp/zstd.c /absolute/path/to/vendor/maintenance/zstd-in.c
```

The script then performs the same namespace substitutions as nanopb, except that
compile-time-only names in `symbols.cmake` remain unchanged in the imported text.
CI runs the same offline integrity/build/CTest commands as humans, not the network
fetch or full source reproduction. Reproduction is required upgrade evidence.

See [dependency policy](../DEPENDENCIES.md) and the
[upgrade skill](../.pi/skills/dependency-upgrade/SKILL.md). Vulnerability scanning
of this initial import is deferred to a follow-up, not represented as passing.
