# Private dependencies

These dependencies are bundled for libdd-c's internal use. Their headers and
symbols are not part of libdd-c's public API. Configure, build and tests use the
checked-in sources without downloading dependencies.

| Dependency | Version | Purpose | License |
| --- | --- | --- | --- |
| Verstable | 2.2.1 | Hash table | MIT |
| rapidhash | V3 | Hashing | MIT |
| nanopb | 0.4.9.3 | Protobuf encoding | Zlib |
| Zstandard | 1.5.7 | Compression | BSD-3-Clause |

## Configuration and limitations

- **nanopb:** Encoding only; no decoder or code generator. Heap allocation is
  disabled and custom streams are enabled.
- **Zstd:** Compression only, with the fast compression strategy. Threading,
  assembly, legacy support and tracing are disabled. Zstd does not allocate its
  own working memory. The libdd-c code using it must supply a memory buffer.
  Internal allocation attempts fail. The generated header exposes only the context
  initialization, one-shot compression and error-checking functions used here.
- Dependency symbols use the `ddc_profile_private_` prefix to avoid collisions
  with other copies of these libraries. `symbols.cmake` supplies additional
  renaming rules at compile time.

License texts are in [`licenses/`](licenses/); see
[`LICENSE-3rdparty.csv`](../LICENSE-3rdparty.csv) for sources and copyrights.
Datadog-owned code and configuration use the root [LICENSE](../LICENSE) and
[NOTICE](../NOTICE). Keep the applicable licenses and notices when distributing
source or binaries.

## Build and test

Requires CMake >= 3.21, a C11 compiler and, for checks/tests, Python >= 3.9.
Run from the repository root:

```sh
cmake -S . -B build/vendor -DDDC_BUILD_VENDOR_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/vendor --config Release
ctest --test-dir build/vendor -C Release --output-on-failure --no-tests=error
```

CTest runs a smoke test, checks dependency file checksums and tests the maintenance
tools. The smoke test covers the hash table, hashing, Protobuf encoding and Zstd
compression. It does not independently decode the compressed output.
To check dependency files without building, run `python3 tools/dependencies.py check`.

For sanitizer checks, use a separate build directory and add
`-DDDC_SANITIZERS=address,undefined` on supported platforms. See the
[sanitizer instructions](../tests/sanitizers/README.md) for platform-specific
options.

## Updating dependencies

[`manifest.json`](manifest.json) records exact source versions, URLs, checksums
and the source repositories used to produce the checked-in files. Follow the
[dependency policy](../DEPENDENCIES.md) and
[upgrade instructions](../.pi/skills/dependency-upgrade/SKILL.md) when updating.

To check that the upstream sources and our changes recreate the checked-in files:

```sh
python3 tools/dependencies.py fetch --cache /tmp/libdd-c-upstream
python3 tools/dependencies.py reproduce --cache /tmp/libdd-c-upstream
```

Only `fetch` uses the network. `reproduce` checks the downloaded files, reapplies
our changes, regenerates Zstd using the script from the pinned release, and
compares the results with the checked-in files without modifying them.
For Zstd changes, `generate-zstd --cache /tmp/libdd-c-upstream` writes the generated
C/header files and refreshes their checksums and the configuration checksum.
The recipe and header declaration lists are in `tools/zstd_vendor.py`.
CI runs the build and CTest checks, not `fetch` or full source regeneration.
Verify new versions and checksums against upstream release information; changing
a file and its recorded checksum does not verify where it came from.

## Security checks

Requires Python >= 3.9 and network access, without credentials or extra packages:

```sh
python3 tools/check_dependency_advisories.py --output build/dependency-advisories.json
```

Run this locally before releases or dependency updates (see
[release-vulnerability-check](../.pi/skills/release-vulnerability-check/SKILL.md)).
The check queries OSV for exact commits and lists public upstream GitHub advisories.
Only public upstream identifiers are sent, not source code. Exit 0 means no
unreviewed advisories, exit 1 means advisories need review, and exit 2 means a
lookup, response, or report error. No findings is not proof of complete coverage.

`advisory_review` in the manifest records individual GitHub advisory reviews,
including the nine existing nanopb records. Reviews require the same pin, resolved
commit, advisory `updated_at`, and `context_sha256`. The context fingerprints the
imported-file inventory and `vendor/CMakeLists.txt`; its value is in the report.
Re-review before updating these records, and when dependency usage changes.
New or changed GitHub advisories and all OSV matches need review. There are no
blanket project exclusions.
