# Explicit string retention validation

Candidate: SSH-signed commit
`1efe5ea5be96c36bf90906a1d2efcb20e1742261`, on top of
`c7c8a8520c99fddb87f04f8a1fe76258f2854dfa`, local branch
`r1viollet/prof-16455-essential-code`. `candidate.patch` and `snapshot.json`
identify the exact tested content. The manifest was recorded before committing;
its working-tree label is not a commit ID. All 49 tracked candidate files match
the manifest and the signed commit. No source changes were needed after testing.

The first signed commit attempt failed with
`Couldn't sign message (signer): communication with agent failed?`.
Signing was not disabled. `ssh-add -l` subsequently enumerated four keys; this
alone did not establish signing worked. After the user authorized retrying the
signed commits and pushing the existing branches, candidate signing succeeded.
Both the failed attempt and successful retry logs are retained. Scoped Git
attributes preserve raw logs, patch context and Windows artifacts verbatim.

## Change

- Reset retains every cached string until explicit clear or destruction.
- `ddc_profile_clear_strings` releases the string map and payload blocks without
  allocating. It requires an empty generation, normally immediately after reset.
- NULL or non-empty generations return INVALID before mutation. Configuration,
  compression workspace and non-string working storage remain intact.
- String age/use fields, completed-output marking, eviction and deferred
  compaction are removed. Redundant arena live-byte accounting is also removed.
- Non-string completed-export demand history and capacity recovery are unchanged.
- No new allocator, shared storage handle, public ownership mode or dependency.

## Results

- macOS arm64, LLVM 20.1.8: Release 7/7 CTests; optimized UBSan 6/6. The archive
  symbol audit runs only on the non-instrumented archive and includes 12 public
  definitions. Latest binaries include the full post-clear allocation-failure
  sweep and the assertion that serialization does not allocate a new workspace.
- Default standalone component: C-only build passed, with no C++ compiler or
  fetched test dependencies.
- LLVM 20.1.8 formatting and production clang-tidy passed. Tidy suppresses existing
  vendor/header diagnostics and the two existing local complexity exclusions.
- Linux x86_64, glibc 2.35: GCC 11.4 ASan+UBSan Debug 6/6 CTests; Clang 16 optimized
  UBSan 6/6. Both generated the semantic fixture successfully. The runner records
  fatal sanitizer options and per-file hashes. The pinned upstream Zstd 1.5.7
  decoder archive was verified and extracted offline into the isolated root.
- Windows x64 MSVC Release: 7/7 CTests, including COFF audit and C/C++ consumers.
  Worker job `20261116T113853Z-run-script-libdd-c-2c346634`, succeeded, exit 0.
  Archive/member hashes checked before compiling in
  `C:\Repos\libdd-c-strings-20261116T113817Z`, not the SMB share. The owned entry
  script was removed from the source checkout after completion; its content and
  the worker result/log remain in this evidence. The unrelated comparison draft
  was hash-checked unchanged.
- Six fixtures, including the preceding baseline and macOS Release/UBSan,
  Linux ASan+UBSan/UBSan and Windows Release, are compressed-byte-identical:
  `1bff5a40afa1ab836568eee63bbebfb7769f0fd9bc6164974eef54d08bfc33fa`.
  The archived independent upstream Zstd/generated-protobuf checker decoded
  all six: 432 protobuf bytes, matching semantics, references and timestamps.
- A read-only independent review found no blockers. Its test rerun preceded the
  last test additions; the parent rebuilt/reran all platforms on the final
  manifest content afterwards.

No new peak RSS or performance campaign was collected. String memory can grow
without bound until the caller clears or destroys the profile. Profile-count
rotation limits retention age, not peak bytes. Previous allocation/performance
measurements are not measurements of this new policy or its smaller cache entries.

## Regression evidence

`retention_probe.c` uses only APIs present before the change. The same probe and
vendor sources are built against the baseline core and the candidate archive.
It interns a 70,000-byte payload, completes an export/reset, then leaves that
string unused through ten more completed exports.

- Baseline exits 3 at unused cycle 3: requested live bytes drop from 1,565,200 to
  1,495,160. This is allocator accounting, not RSS.
- Candidate exits 0, retains the strings through all ten cycles, and releases all
  allocator-accounted memory on destruction.

The permanent regressions cover successful/failed/repeated/no serialization,
allocation-free retained hits, metadata-only and sampled clear refusal,
output retry, fresh/empty/repeated clears, full storage reacquisition
allocation-failure sweep and retry, stale IDs, byte-identical reconstruction and
preserved non-string working capacity/workspace reuse.

## Failures and limits retained

- Initial local build failed because two constructor initializers still referred
  to the removed arena `live` field. Both were corrected; initial and rebuilt
  logs are retained. An initial local link also warned that the system decoder
  was built for macOS 26.0 while the compiler default target was 16.0. Local final
  builds explicitly target 26.0; no source workaround was introduced.
- The previous independent Clang ASan startup failures remain recorded under
  `../encoded-stacks/linux/initial-clang/`. This change does not diagnose or fix
  that runtime. No Linux Clang ASan or macOS ASan success is claimed here.
- Windows sanitizer and unlisted platform coverage are not claimed.
- Git fetch initially timed out because global URL rules rewrote HTTPS to SSH.
  Fetch succeeded with a command-local exact SSH-to-HTTPS URL rule and the
  existing GitHub credential helper. No persistent Git configuration changed.
- PR #7 still says the retention policy is unchanged and there is no memory-policy
  redesign. No PR description or comment was posted. Suggested replacement:
  "Preserve aggregation semantics, non-string capacity recovery, reusable
  workspace and streaming nanopb/Zstd output. Replace automatic string eviction
  with caller-controlled clearing at empty generation boundaries."

## Reproduction

Apply `candidate.patch` to the base commit in a separate checkout/worktree. Use
that checkout as `SOURCE_ROOT` below. `baseline_profile_aggregation.c` is the
unmodified core from the base commit; vendor inputs come from the candidate and
are unchanged.

```sh
cmake -S /path/to/candidate -B /tmp/ddc-strings-test \
  -DCMAKE_BUILD_TYPE=Release \
  -DDDC_PROFILING_BUILD_TESTS=ON -DDDC_PROFILING_BUILD_EXAMPLES=ON
cmake --build /tmp/ddc-strings-test -j4
ctest --test-dir /tmp/ddc-strings-test --output-on-failure

cmake -S /path/to/this/evidence/regression -B /tmp/ddc-strings-regression \
  -DCMAKE_BUILD_TYPE=Release -DSOURCE_ROOT=/path/to/candidate \
  -DCANDIDATE_ARCHIVE=/tmp/ddc-strings-test/profiling/libddc_profiling.a
cmake --build /tmp/ddc-strings-regression -j4
/tmp/ddc-strings-regression/probe_baseline  # expected exit 3
/tmp/ddc-strings-regression/probe_candidate # expected exit 0
```

On this macOS host, use LLVM 20.1.8, `-DCMAKE_OSX_DEPLOYMENT_TARGET=26.0`,
`-DCMAKE_AR=/usr/bin/ar` and `-DCMAKE_RANLIB=/usr/bin/ranlib` as recorded in the
logs. The Linux runner uses an isolated source/decoder/build root; inspect
`prepare-linux.py` and `run_essential_sanitizers.py` for the exact commands and
local offline archive location. Windows uses the recorded immutable snapshot
manifest and worker entry. Temporary paths in the evidence are campaign-specific.
