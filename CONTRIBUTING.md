# Contributing

OpenXCloud is a native C++17 client for smart TVs. Keep changes small, testable on a host
where possible, and verified on real hardware before release. Contributions are licensed
under the project's MIT licence. Report vulnerabilities privately per [SECURITY.md](SECURITY.md).

## Setup

Requirements: C++17 compiler (Clang or GCC), CMake >= 3.16, Ninja, Python 3, Bash. Device
builds need the webOS buildroot toolchain; see [native-app/README.md](native-app/README.md).

```sh
cd native-app
./tests/run-host-tests.sh
```

No TV, network or toolchain is needed for host tests.

## Branches and pull requests

We use trunk-based development on `main`:

- Open feature and issue-fix PRs against `main`. Merging app changes to `main` runs CI and
  publishes the rolling OpenXCloud Preview channel (tag `preview`) for testers.
- Docs-only changes (`*.md`, `docs/**`, `LICENSE`, `.github/pull_request_template.md`) skip
  ARMv7 builds and preview publishing.
- Releases are immutable `vX.Y.Z` tags on `main`, prepared by maintainers with
  `native-app/tools/prepare-release.sh <X.Y.Z>`. Feature and fix PRs do not bump versions;
  add user-visible changes to [`CHANGELOG.md`](CHANGELOG.md) under `[Unreleased]`.
- Both Homebrew channel URLs stay fixed: Stable
  `https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json` and Preview
  `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json`.
- Keep PRs focused on one topic. Fill in the PR/MR template, link the issue where possible,
  and include before/after screenshots or video for UI changes.
- State what you tested and on which TV model and webOS version. If it was not
  device-tested, say so.

## Code guidelines

- Follow the hexagonal layout and repository rules in [AGENTS.md](AGENTS.md) and
  [docs/HEXAGONAL.md](docs/HEXAGONAL.md). Keep pure logic in `core/` free of SDL, NDL,
  evdev, HTTP, filesystem and POSIX calls.
- Match `-Wall -Wextra` clean C++17 style. Include what you use and avoid platform
  assumptions that break legacy webOS 4 or modern webOS.
- Keep UI strings in `xs::i18n::tr("English source string")` with translations or explicit
  fallback. Use shared theme tokens and verify TV remote, Magic Remote and controller
  navigation, long strings, empty/loading/error states.
- Add host tests only for logic where a silent regression is costly, and update existing
  tests when a contract changes. Tests must be deterministic and not need a TV or network.
- Do not add dependencies without a pinned version, licence entry and IPK size check.
- Never commit tokens, account names, personal data, private IPs, raw logs/screenshots,
  build outputs, `.local/` or firmware. See [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md).
- AI-assisted changes must be disclosed and hold the same review and verification bar.
  Report only checks actually run.
- Respect the independent project identity; see [brand/README.md](brand/README.md).

## Issues

Bug reports should include TV model, webOS version, app version, input devices, expected
and actual behavior, and reproduction steps. Redact tokens, account identifiers and network
addresses. Security issues go through private reporting only.
