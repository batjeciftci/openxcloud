# Contributing to OpenXCloud

OpenXCloud is an independent, non-commercial native C++17 client for smart TVs. Human
contributors, hardware testers, bug reports, feature requests, translations, and pull
requests are welcome. Contributions are licensed under the MIT licence ([LICENSE](LICENSE)).
Report security vulnerabilities privately per [SECURITY.md](SECURITY.md).

## Report issues or hardware results

Use [GitHub Issues](https://github.com/batjeciftci/openxcloud/issues/new/choose) to file a
**Bug report**, **Feature request**, or **Hardware test report**. Always include the TV or
device model, OS version, and app version, and redact tokens, emails, gamertags, private
IPs, and personal avatars before uploading logs or screenshots.

## Quick start

Requirements: C++17 compiler (Clang or GCC), CMake >= 3.16, Ninja, Python 3, Bash. Run from
the repository root (no TV or network required):

```sh
make doctor   # check toolchain and third_party/install-host
make check    # boundaries + hygiene + C++ host tests + Python suites
```

For concurrency/protocol changes, also run `make test-san` (ASan+UBSan and TSan). For UI
changes, run `make preview` to inspect deterministic 1080p and 720p renders.

## Pull requests and branches

- **Trunk-based on `main`**: open focused PRs targeting `main`. Merging app changes publishes
  the rolling Preview channel; docs-only changes skip platform builds.
- **No version bumps in feature PRs**: maintainers tag releases with
  `release/scripts/prepare-release.sh <X.Y.Z>`. Add user-visible changes under `[Unreleased]`
  in [CHANGELOG.md](CHANGELOG.md).
- **Honest hardware scope**: state exactly which commands you ran and which physical device
  (model + OS version) you tested. If hardware was not tested, say so explicitly.
- **AI assistance**: disclose AI-assisted changes and meet the same review and verification
  bar; do not add AI `Co-Authored-By` trailers.

## Engineering rules

- Follow [AGENTS.md](AGENTS.md) and [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): keep
  `packages/core/` pure C++17 with zero OS/SDL/JSON/threads/clocks, and keep
  `packages/shell/` free of platform headers.
- Keep code `-Wall -Wextra -Werror` clean, RAII-first, and free of U+2014 em dashes
  (`make boundaries` enforces this).
- Put visible UI strings through `xs::i18n::tr("...")` and check TV remote, gamepad, and
  touch navigation parity.
- Never commit tokens (`tokens.json`), account data, private IPs, raw logs/screenshots,
  build outputs, `third_party/`, `conf/`, or `.local/` (see
  [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md)).
- Respect independent project branding in [brand/README.md](brand/README.md).
