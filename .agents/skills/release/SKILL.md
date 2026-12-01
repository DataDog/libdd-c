---
name: release
description: Prepare and cut a libdd-c source release by bumping VERSION, running the vulnerability check and local build/test validation, tagging vX.Y.Z, and reviewing the draft GitHub release.
---

# Cut a libdd-c release

Read `VERSION`, `CMakeLists.txt`, and `CONTRIBUTING.md` (Releases section) first.
Respect user permissions before pushing commits, creating tags, or publishing a
GitHub release.

1. **Confirm release scope and version.** Check `git log` since the previous tag
   and agree on the target semantic version `X.Y.Z` (no `v` prefix in `VERSION`;
   the Git tag will be `vX.Y.Z`). Verify `main` is green and all intended PRs
   are merged.

2. **Bump `VERSION`.** Update the root `VERSION` file to `X.Y.Z` and verify
   CMake configures cleanly with the new `libdd_c_VERSION` / `DDC_VERSION`:

   ```sh
   cmake -S . -B build/release-check \
     -DDDC_BUILD_VENDOR_TESTS=ON \
     -DDDC_BUILD_PROFILING=ON \
     -DDDC_PROFILING_BUILD_TESTS=ON \
     -DCMAKE_BUILD_TYPE=Release
   cmake --build build/release-check
   ctest --test-dir build/release-check --output-on-failure --no-tests=error --timeout 60
   ```

3. **Run the vulnerability check.** Follow
   `.agents/skills/release-vulnerability-check/SKILL.md` to verify vendor
   integrity and check `vendor/manifest.json` pins against OSV and upstream
   GitHub advisories. Do not proceed with unreviewed findings or an incomplete
   (exit `2`) check.

4. **Check formatting and Python lint:**

   ```sh
   uvx ruff==0.17.5 check .
   uvx ruff==0.17.5 format --check .
   ```

   If Clang 20.1.8 is available locally, optionally dry-run source packaging
   against the release commit:

   ```sh
   python3 -m tools.package_source --tag vX.Y.Z --output build/source-release
   ```

5. **Land the version bump.** Open a PR for the `VERSION` update (and any
   manifest advisory review updates from step 3), wait for review and green CI,
   and merge to `main`.

6. **Tag and verify the draft release.** Only after explicit user confirmation,
   create a signed tag `vX.Y.Z` matching `VERSION` on the merged `main` commit
   and push it:

   ```sh
   git tag -s vX.Y.Z -m "Release vX.Y.Z"
   git push origin vX.Y.Z
   ```

   Pushing a protected `vX.Y.Z` tag runs CI to build
   `libdd-c-vX.Y.Z-source.tar.gz` and `SHA256SUMS` and creates a **draft** GitHub
   release. Verify the draft release assets, `SHA256SUMS`, and release notes
   before publishing manually.

7. **Report before publishing.** Summarize the target `vX.Y.Z` tag, commit SHA,
   vulnerability-check outcome (including coverage gaps), CI status, and any
   remaining prerequisites from `CONTRIBUTING.md`.
