# Dependency policy

The Profiling Runtime team (`@DataDog/profiling-runtime`, repository CODEOWNERS)
owns the private dependency inventory, updates and advisory triage. A dependency
change needs an owning-team reviewer. Consumers own notices in their distributed
artifacts; keep the applicable root NOTICE, inventory, license texts and embedded
notices with redistributed source/binaries.

## Admission and upgrades

- Keep dependencies private and limited to what the library needs. No downloads
  during configure/build/tests. Do not add profiling features to vendor updates.
- Pin immutable upstream sources and verify checksums against reviewed upstream
  releases/commits. Record origin, version, license, provenance and local changes
  in `vendor/manifest.json` and `vendor/README.md`.
- Preserve upstream code/notices. Keep configuration and reproducible local
  modifications distinguishable. Separate mechanical imports/regeneration from
  authored build, policy and tooling changes in reviewable commits.
- Use the [dependency-upgrade skill](.pi/skills/dependency-upgrade/SKILL.md) or its
  documented commands directly. Humans and CI use the same offline integrity,
  Ruff, build and CTest checks. Include full source-reproduction evidence for
  upgrades. Review licenses, symbol exposure and supported-platform results.

## Advisories and exceptions

The owning team reviews upstream security advisories when upgrading and at least
monthly, and triages relevant reports when received. Check GitHub Security
Advisories/OSV and upstream advisories for each pinned version, including embedded
Zstd components. Scan both inventory and source where supported. Record scanner,
version, date, coverage, findings and unresolved uncertainty in the update PR or
linked tracking ticket. A checksum or version match is not a vulnerability scan.

Assess reachability in the constrained build, severity and consumer exposure;
record the evidence and a remediation owner/target date. Prioritize exploitable
high/critical findings immediately and notify affected consumers through the
team's security process. Unsupported detection or an empty report is not evidence
of safety. Use Datadog's security reporting process for sensitive issues.

Any deferred finding or policy deviation needs a tracking ticket with the affected
dependency/pin, finding or rule, rationale/reachability, mitigations, named owner,
reviewer approval and explicit expiry date. Owning-team approval is required;
security-risk acceptance also requires the appropriate security reviewer. Revisit
before expiry and on a new advisory, upgrade or exposure change. Renew only with
fresh review, never silently or without an expiry date.

Initial import under PROF-16455: vulnerability scanning is explicitly deferred to
a follow-up PR. It has not passed a vulnerability gate. This is pending security
work, not an approved exception or an assertion that there are no vulnerabilities.
The owner, tracking ticket and due date for that follow-up remain to be assigned.
