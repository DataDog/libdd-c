# Dependency policy

The Profiling Runtime team maintains and reviews dependency changes
(see CODEOWNERS).

- Keep dependency headers and types out of libdd-c's public API.
  Use private symbol prefixes and hidden visibility where supported.
- Check in the required sources. Configure, build and tests must not
  download dependencies.
- Record exact source versions, URLs, checksums and local changes in
  `vendor/manifest.json` and `vendor/README.md`.
- Preserve license texts and copyright notices. Include the applicable
  licenses, notices and dependency list when distributing source or binaries.

Follow the [upgrade instructions](.pi/skills/dependency-upgrade/SKILL.md)
when adding or updating dependencies.
