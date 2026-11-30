---
name: dependency-upgrade
description: Upgrade private dependencies by verifying sources, reapplying local changes, retaining licenses, and running tests and security checks.
---

# Upgrade a private dependency

Read `DEPENDENCIES.md`, `vendor/README.md`, `vendor/manifest.json` and the current
diff first. Identify the dependency, why it needs an update, which consumers it
must support and a reviewer from the owning team. This skill uses the same
repository checks as a human; it does not replace review or add an agent-only
approval step.

1. **Verify sources.** Check the upstream release or commit, release notes, license
   and security advisories. Resolve release tags to exact commits, or use a release
   archive identified by its checksum. Verify new sources and checksums against
   upstream information, independently of the proposed replacement files. Record
   where the source came from and how you verified it. Do not reuse checksums from
   old versions or download dependencies during CMake configure/build.
2. **Reapply local changes.** Inspect existing local changes before updating them.
   For nanopb, keep heap allocation disabled, custom streams enabled and the notices
   describing our changes. For Zstd, compare its upstream generation input with
   `vendor/maintenance/zstd-in.c`. Check the enabled compression strategies and use
   of caller-provided workspace. `tools/zstd_vendor.py` runs the pinned release's
   amalgamator and selects the declarations for `zstd.h` from its upstream header.
   Keep `HEADER_TYPES` and `HEADER_FUNCTIONS` limited to what consumers use. Extend
   the extraction rules when adding types; do not rewrite upstream structures or
   enums by hand. Missing or ambiguous declarations must fail generation. Review
   signature changes, excluded files and headers, and retain licenses and comments.
   Review our symbol renaming and the private `symbols.cmake` map, including extra
   symbols produced by the compiler. Avoid unrelated edits to upstream code.
   Review any changes to the steps needed to recreate the checked-in files.
3. **Update records.** Update versions, exact commits, URLs for those source versions
   and SHA256 checksums for downloaded and checked-in files in `vendor/manifest.json`.
   Update `vendor/README.md`, root `LICENSE-3rdparty.csv`, `NOTICE` and the relevant
   `vendor/licenses/` texts. Keep notices within the source and record license
   changes. Commit imported or regenerated code separately from our configuration
   and tooling changes.
4. **Run the shared checks** from the root (Python >= 3.9, CMake >= 3.21, C11).
   Use a fresh cache directory when source pins change. For Zstd changes, after
   `fetch` below, run
   `python3 tools/dependencies.py generate-zstd --cache /tmp/libdd-c-upstream`
   before `reproduce`. This writes `vendor/zstd.c` and `vendor/zstd.h` and updates
   their checksums and the configuration checksum in the manifest. Review those
   outputs; byte-for-byte reproduction does not establish that the recipe is correct.

   ```sh
   python3 tools/dependencies.py fetch --cache /tmp/libdd-c-upstream
   python3 tools/dependencies.py reproduce --cache /tmp/libdd-c-upstream
   uvx ruff==0.17.5 check .
   uvx ruff==0.17.5 format --check .
   cmake -S . -B build/vendor -DDDC_BUILD_VENDOR_TESTS=ON -DCMAKE_BUILD_TYPE=Release
   cmake --build build/vendor --config Release
   ctest --test-dir build/vendor -C Release --output-on-failure --no-tests=error
   ```

   Only `fetch` downloads dependency sources; `uvx` installs the required Ruff
   version when needed. Ruff's version and rules are in `pyproject.toml`; an
   already-installed matching `ruff` runs the same checks. The `reproduce` command
   checks cached source hashes before running scripts from the release.
   CTest checks dependency files and runs the smoke test and Python tooling tests.
   Repeat in clean build directories for the relevant Debug/Release and sanitizer
   configurations. Test supported Linux/macOS/Windows builds. Use `nm` or `dumpbin`
   to check the static library's symbols against the map; dependency symbols must
   have the private prefix. Test existing consumers too, including encode/decode
   round trips where relevant. List unavailable platforms and other gaps.
5. **Scan vulnerabilities.** Use the team's supported scanner on the updated
   dependency list and sources, including code bundled within Zstd. Check upstream
   advisories and GitHub Security Advisories/OSV. Record the tool and version, date,
   inputs, what was checked, findings and anything the scanner could not check.
   If the scanner cannot recognize copied or combined source files, manually check
   the exact versions against advisories and whether affected code can run. Record
   the results. The integrity checker is not a security scanner. Follow
   `DEPENDENCIES.md` for approved exceptions with expiry dates. Scanning is still
   pending for the initial import; later upgrades still require their own scans.
6. **Report before publishing.** Summarize the imported code, our changes, license
   and security reviews, checks that recreate the dependency files, tests, symbol
   checks and gaps. Get the required approvals and respect the user's permissions
   for commits, pushes and PRs. Do not claim the dependencies are safe when scans
   are missing or findings remain unresolved.
