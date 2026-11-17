---
name: dependency-upgrade
description: Upgrade libdd-c private dependencies with verified sources, reproducible local modifications, notices, tests and advisory review.
---

# Upgrade a private dependency

Read `DEPENDENCIES.md`, `vendor/README.md`, `vendor/manifest.json` and the current
diff first. Identify the dependency, reason for upgrading, supported consumers
and owning-team reviewer. This skill uses ordinary repository checks; it does
not replace review or provide a separate agent-only gate.

1. **Verify sources.** Inspect the upstream release/commit, release notes, license
   and advisories. Resolve tags to immutable commits or use a checksum-pinned
   release archive. Establish authenticity of new hashes independently from the
   proposed replacement files. Record upstream evidence and provenance. Do not
   copy old checksums onto new versions or fetch during CMake configure/build.
2. **Reproduce changes.** Inspect existing local changes before updating them.
   For nanopb, retain the no-allocation/custom-stream settings and alteration
   notices. For Zstd, compare the upstream single-file input against
   `vendor/maintenance/zstd-in.c`, review the constrained strategy/static-workspace
   settings, run the pinned upstream amalgamator and extract matching headers.
   Review identifier substitutions and the private `symbols.cmake` map, including
   compiler-emitted helpers. Preserve unmodified upstream sections. Update
   `tools/dependencies.py` only when the reviewed reproduction recipe changes.
3. **Update records.** Update pins, input/output SHA256 values and immutable source
   URLs in `vendor/manifest.json`; update `vendor/README.md`, root
   `LICENSE-3rdparty.csv`, `NOTICE` and applicable `vendor/licenses/` texts. Retain
   embedded notices and record license changes. Keep upstream import/regeneration
   in a separate commit from authored configuration/tooling changes.
4. **Run the shared checks** from the root (Python >= 3.9, CMake >= 3.21, C11):

   ```sh
   python3 tools/dependencies.py check
   python3 tools/dependencies.py fetch --cache /tmp/libdd-c-upstream
   python3 tools/dependencies.py reproduce --cache /tmp/libdd-c-upstream
   uvx ruff==0.17.5 check .
   uvx ruff==0.17.5 format --check .
   python3 -m unittest discover -s tools -p 'test_*.py'
   cmake -S . -B build/vendor -DDDC_BUILD_VENDOR_TESTS=ON
   cmake --build build/vendor --config Release
   ctest --test-dir build/vendor -C Release --output-on-failure --no-tests=error
   ```

   Only `fetch` uses the network for dependency sources; `uvx` provisions the
   pinned development linter. Ruff's required version and rules are in
   `pyproject.toml`; an already-installed matching `ruff` runs the same checks.
   Reproduction verifies cached source hashes before running upstream code.
   Repeat in a clean directory with applicable Debug/Release and sanitizer
   configurations. Validate supported Linux/macOS/Windows builds; Windows ASan
   infrastructure is separate in PR #9. Review archive symbols using `nm` or
   `dumpbin` against the map; do not expose unprefixed dependency symbols. Once
   consumers exist, run their relevant correctness/round-trip tests too. Report
   unavailable platforms and coverage gaps explicitly.
5. **Scan vulnerabilities.** Use the team's supported dependency/source scanner
   on the updated inventory and sources, including embedded Zstd code. Cross-check
   upstream advisories and GitHub Security Advisories/OSV. Record tool/version,
   date, inputs, coverage and findings. If automatic detection cannot identify
   vendored or amalgamated code, perform and record explicit pinned-version and
   reachability review. Do not treat the integrity checker as a security scanner.
   Follow `DEPENDENCIES.md` for reviewed, expiring exceptions. Initial-import
   scanning is deferred separately; that does not waive scans for later upgrades.
6. **Report before publishing.** Summarize exact import/local changes, license and
   advisory results, reproduction, tests, symbol review and gaps. Obtain required
   approvals and respect the user's commit/push/PR permissions. Do not publish a
   clean security claim with unresolved findings or unperformed scans.
