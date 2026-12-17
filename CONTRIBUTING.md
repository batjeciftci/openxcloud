# Contributing

Thanks for helping improve OpenXCloud. This project is a native C++17 client for smart
TVs; changes should stay small, testable on a host machine where possible, and verified on
real hardware before release.

By contributing you agree that your contribution is licensed under the project's MIT
license (see [`LICENSE`](LICENSE)). Found a security vulnerability? Do **not** open a
public issue or PR — follow [`SECURITY.md`](SECURITY.md).

## Development setup

- C++17 compiler (`clang++` or `g++`), CMake ≥ 3.16, Ninja, Python 3, Bash.
- For device builds: webOS buildroot toolchain
  (`arm-webos-linux-gnueabi_sdk-buildroot`, see `native-app/README.md`) and network access
  for `native-app/tools/fetch-deps.sh`.
- No TV is required for host tests:

```sh
cd native-app
tests/run-host-tests.sh
```

Device build (Linux/macOS host with the toolchain):

```sh
cd native-app
tools/fetch-deps.sh
tools/build-deps.sh webos
tools/build-webos.sh "$(cat ../VERSION)"
```

## Branch naming

Use a descriptive branch: `feat/search-focus-ring`, `fix/retry-queue-state`,
`docs/hexagonal-ports`, `i18n/dutch-strings`, `chore/release-1.0.0`. Avoid vague names
like `test`, `misc`, `changes`.

## Code guidelines

- Follow the existing style and architecture; keep new code in the matching `native-app/{core,adapters,app}/` ring unless
  it belongs in tools/tests/docs.
- Keep pure logic (protocol shapes, catalog parsing, state/transition math, input mapping)
  free of SDL/NDL/evdev/HTTP calls so it stays host-testable; see [`HEXAGONAL.md`](HEXAGONAL.md).
- No platform calls inside core/domain helpers; put OS behavior behind adapters. Do not
  add new platform assumptions (e.g. fixed `/dev/input/eventN`, root-only paths) — probe by
  capability (webOS version, available NDL symbols, sysfs device scan).
- C++17, compile-safe headers (include what you use), no C++20-only features, keep
  `-Wall -Wextra` warnings down.
- Never commit tokens, gamertags/emails, private IPs, captured streams, or build outputs
  (`conf/`, `tokens*.json`, `build/`, `*.ipk`, `third_party/` are ignored). Redact logs
  and screenshots.
- Dependencies: avoid adding new ones; if necessary, pin a version/commit, record the
  license in `native-app/THIRD_PARTY_NOTICES.md` and `native-app/licenses/`, and keep the
  IPK size target (< 5 MB compressed) in mind. Third-party builds use `-O1`/`-O2`, not `-O3`.
- UI: use the shared theme tokens (colors, contrast, focus ring, radius, spacing). All
  cards are rounded; focus must be visible on every screen and work with TV remote D-pad,
  Magic Remote and controller D-pad/A/B. Verify with long strings and empty/error/loading
  states.
- i18n: all visible strings must go through `xs::i18n::tr("English source string")`. Add the
  English key to the table in `i18n.cpp` with translations for every supported language
  (or leave a clearly noted English fallback). Never hard-code user-visible text directly in
  draw calls; keep strings as complete phrases so translators have context. Do not persist
  language inside the i18n module — the caller owns settings.
- Tests: add host tests only for logic where a silent regression is costly (parsers, URL/
  session state rules, input state, token/settings handling). Tests must be deterministic
  and not require a TV or network. Update existing tests when a contract changes; do not
  delete assertions to make a build pass.
- Versioning: do not bump `VERSION`/`appinfo.json` or edit release tags in feature PRs;
  maintainers cut releases according to [`SEMVER.md`](SEMVER.md). Update
  [`CHANGELOG.md`](CHANGELOG.md) under `[Unreleased]` in the same PR.

## Agent/AI-assisted contributions

Read [`AGENTS.md`](AGENTS.md) before editing. It contains the repository commands,
architecture boundaries, platform/brand rules, security constraints and known footguns.
AI-assisted changes follow the same review bar as handwritten ones; disclose the tool in
the PR/MR template and report only checks you actually ran.

## Pull requests / merge requests

- Fill in every section of `.github/pull_request_template.md` (GitHub) or
  `.gitlab/merge_request_templates/Default.md` (GitLab): ELI5, what changed, why, linked
  issue, testing, visual proof for UI changes, performance impact, risk/rollback and
  checklist. Releases use `.gitlab/merge_request_templates/Release.md` where applicable.
- Keep each PR/MR focused on one topic. Include before/after screenshots or video for UI
  changes. Authoritative/reference captures use real TV catalog/library/console/game data
  with PII removed or masked; deterministic host fixture renders are development smoke
  helpers only. Never include tokens, account identifiers, emails, private IPs or personal
  avatar photos; see [`docs/DIAGNOSTICS.md`](docs/DIAGNOSTICS.md).
- Link an issue for bugs/features where possible. Outside contributors: open an issue
  first for non-trivial changes.
- CI runs host tests and a webOS cross-build; also state what you tested on real hardware
  (TV model, webOS version) or explicitly say it was not device-tested.
- Maintainers manage version bumps, tags, Homebrew manifests, and releases.
- Respect the independent hobby-project identity: no implied Xbox/Microsoft, LG/webOS or
  Samsung/Tizen affiliation; see [`brand/PLATFORMS.md`](brand/PLATFORMS.md).

## Reporting bugs and requesting features

Use the issue templates in `.github/ISSUE_TEMPLATE/`. Include TV model, webOS version,
app/IPK version, whether a controller or only the remote was connected, and steps to
reproduce. Redact account identifiers, tokens, and network addresses. Security issues go
through private reporting only (see [`SECURITY.md`](SECURITY.md)).
