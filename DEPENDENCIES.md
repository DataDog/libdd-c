# Dependency policy

The Profiling Runtime team (`@DataDog/profiling-runtime`, repository CODEOWNERS)
maintains the dependency list, handles updates and reviews security reports.
Dependency changes need a reviewer from that team. Consumers must include the
applicable root NOTICE, dependency list, license texts and notices within the
source when distributing source code or binaries.

## Adding and updating dependencies

- Keep dependencies private and limited to what the library needs. No downloads
  during configure/build/tests. Do not add profiling features to vendor updates.
- Use exact commits or release archives with recorded checksums. Verify sources
  and checksums against upstream release information you have reviewed. Record
  source URLs, versions, licenses, how the sources were verified and our local
  changes in `vendor/manifest.json` and `vendor/README.md`.
- Preserve upstream code and notices. Document our build settings and source
  changes separately, and keep the steps needed to reapply them. Commit imported
  or regenerated code separately from our build scripts, policy and tooling.
- Use the [dependency-upgrade skill](.pi/skills/dependency-upgrade/SKILL.md) or run
  its documented commands directly. Run the same offline integrity, Ruff, build
  and CTest checks locally and in CI. For upgrades, show that the upstream sources
  and documented changes recreate the checked-in dependency files exactly. Check
  licenses, confirm dependency symbols keep their private prefix, and test the
  supported platforms.

## Advisories and exceptions

The owning team checks upstream security advisories when upgrading and at least
monthly, and reviews relevant reports when received. Check GitHub Security
Advisories/OSV and upstream advisories for each dependency version, including code
bundled within Zstd. Scan both the dependency list and source where supported.
Record the scanner and version, date, what was checked, findings and anything
still unknown in the update PR or linked tracking ticket. A checksum or version
match is not a vulnerability scan.

Check whether vulnerable code is included and can run in our build, how serious
the issue is, and which consumers are affected. Record the evidence, who will fix
the issue and the target date. Address exploitable high/critical findings
immediately and notify affected consumers through the team's security process.
If a scanner cannot recognize the code, or reports no findings, that does not
prove the code is safe. Use Datadog's security reporting process for sensitive
issues.

To defer a finding or depart from this policy, create a tracking ticket. Include
the affected dependency and version, the finding or policy requirement, the
reason, whether affected code can run, mitigations, a named owner, reviewer
approval and an expiry date. The owning team must approve; accepting a security
risk also requires approval from the appropriate security reviewer. Review
exceptions before they expire and on new advisories, upgrades or changes in how
the dependency is used. Do not extend an exception without a new review and expiry
date.

Vulnerability scanning for the initial import (PROF-16455) is still pending and
planned for a follow-up PR. Deferring this work is not an approved security
exception or a claim that the dependencies have no vulnerabilities. The follow-up
still needs an owner, tracking ticket and due date.
