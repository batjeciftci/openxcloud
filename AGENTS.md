# AGENTS.md — OpenXCloud

Instructions for AI coding agents and contributors working in this repository. If a
tool-specific instruction file exists, this file is the source of truth.

## Project context

OpenXCloud is an **independent, non-commercial hobby/community project** that maximizes
native performance on all smart TVs and devices, including keeping older/less powerful
hardware usable. It is not part of, affiliated with, endorsed by or sponsored by
Microsoft/Xbox, LG/webOS or Samsung/Tizen.
Compatibility references (Xbox Cloud Gaming, Remote Play, webOS) are nominative only.

- First target: LG webOS (C++17 native client, no Chromium).
- Planned targets: Samsung Tizen, Android TV/Android; share core/domain logic and brand
  masters, adapt platform/media/input layers per target.
- Source tree: `native-app/` (`core/domain`, `core/ports`, `core/application`, `adapters/`,
  `app/`, `webos/`, `tools/`, `tests/`, `licenses/`).
- Brand masters: `brand/`; platform-specific app assets: `native-app/webos/app/`.
- Private/local material: `.local/` (gitignored; never commit it).

## Commands

Run from `native-app/` unless noted.

| Purpose | Command |
|---|---|
| Host tests + core boundary check (pure logic; no TV/network) | `./tests/run-host-tests.sh` |
| Fetch third-party sources | `tools/fetch-deps.sh` |
| Build third-party deps (host / TV / both) | `tools/build-deps.sh host` / `webos` / `all` |
| Cross-build IPK + Homebrew manifest | `tools/build-webos.sh "$(cat ../VERSION)"` |
| Install IPK over SSH (dev TV) | `tools/tv-install.sh dist/<app-id>_<version>_arm.ipk` |

Cross-build requires the webOS buildroot toolchain (`arm-webos-linux-gnueabi_sdk-buildroot`,
`WEBOS_TOOLCHAIN` override) and populated `third_party/`. Do not claim a cross-build or
device test unless you actually ran it.

## Checks and verification

- Before finishing, run the cheapest checks covering your change. For C++/pure-model
  changes that is `./tests/run-host-tests.sh`; for tooling, run the script and validate its
  output; for docs only, check links/commands you changed.
- There is no need to run the full suite for a docs-only change. Run targeted checks after
  the **last** edit.
- Tests are the exception, not the default: add a test only for logic where a silent
  regression is costly (parsers, URL/session resolution, input mapping/state, persistence,
  security boundaries). Tests must be deterministic, isolated, call real code with minimal
  mocks, and fail if the fix is reverted. Do not test wiring, copy, constants or UI behavior.
- Device behavior (NDL/SS4S video/audio, evdev, Bluetooth2, SDL/webOS lifecycle) must be
  verified on a real TV or explicitly reported as not device-tested, with TV model and
  webOS version.
- Report the exact commands you ran and their results; never fabricate verification.

## Architecture rules

- Keep `core/` pure C++17 (`core/domain`, `core/ports`, `core/application`) with no SDL,
  NDL/SS4S, evdev, curl, OpenSSL, libdatachannel, `nlohmann/json`, filesystem, network or
  POSIX/OS headers; it must compile on a host. Run `tools/check-core-boundaries.sh`
  (CMake `check-core-boundaries`) before finishing core changes.
- Put platform behavior behind adapters: `adapters/protocol/xbox/` (all Xbox wire
  vocabulary, endpoints, parsers), `adapters/transport/webrtc/`, `adapters/platform/webos/`
  (SS4S/NDL sink, capability probe, `cloudgame_active`, Luna/Bluetooth),
  `adapters/input/{evdev,remote}/`, `adapters/ui/sdl/`, `adapters/storage/file/`.
  `app/webos/main_webos.cpp` is the webOS composition root; `app/host/` and `app/preview/`
  are non-shipping host tools.
- Follow `docs/HEXAGONAL.md` for implemented boundaries and vocabulary; do not invent a
  second parallel convention. Do not add wire names (`titleId`, `serverId`, `sessionPath`,
  `xgpuweb`, `transferUri`, etc.) to `core/` or UI view models.
- Reuse before reimplementing. Name files/modules after the concrete domain concept, never
  `utils`, `helpers`, `common` or `misc`. Comments only when code does not say it; keep
  them to one concise line.
- C++17 only, `-Wall -Wextra` clean. Do not add dependencies without a pinned version,
  license entry in `native-app/THIRD_PARTY_NOTICES.md` and `native-app/licenses/`, and a
  size check (< 5 MB compressed IPK target).

## Platform and UI rules

- webOS 4.10 ARMv7 (NDL v1, 30 fps cap) and webOS 5+/11.2 (`ndl-webos5`, up to 60 fps) both
  matter. Never regress legacy webOS 4 while improving modern TVs.
- Raw evdev gamepads only (`/dev/input/eventN`); never require `js0` or a fake
  `/proc/bus/input/devices`. Filter ghost/power-off pads and export the first physical pad
  as gamepad 0.
- `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` (`SDL_WEBOS_CLOUDGAME_ACTIVE`) is set only on webOS
  ≥ 8.3; never on webOS 4.
- All visible UI strings go through `xs::i18n::tr("English source string")`; add
  translations in `i18n.cpp` for supported languages or leave an explicit English fallback.
- Respect theme tokens (contrast, focus ring, rounded cards, spacing). Every screen must be
  navigable with TV remote D-pad + controller D-pad/A/B; verify long translations and
  empty/loading/error states.
- Branding must follow `brand/README.md` and `brand/PLATFORMS.md`: platform-neutral mark,
  palette and tagline; no Xbox/Microsoft/LG/Samsung logos or names in identity assets.

## Security and privacy

- Never commit tokens (`tokens.json`), account names/emails, private IPs, screenshots/logs
  with account data, build outputs (`build/`, `*.ipk`), `third_party/`, `conf/` or `.local/`.
- Use only test/seeded data in PR screenshots; redact logs and network addresses.
- Never embed a GitHub token or credentials in the client. Future crash reporting must be
  opt-in and go through a proxy/GitHub App, not a client-side secret.
- Report vulnerabilities privately per `SECURITY.md`.

## Versioning, releases and Homebrew

- `VERSION`, `native-app/webos/app/appinfo.json` version, git tags (`vX.Y.Z`), IPK filename
  and Homebrew manifest `version` must agree (see `docs/SEMVER.md`). Maintainers manage
  version bumps, tags and releases; feature PRs do not bump versions.
- Update `CHANGELOG.md` under `[Unreleased]` for user-visible changes.
- `homebrew/apps.json` uses the webosbrew `HomebrewRepository` schema
  (`{"packages":[...]}` with inline `manifest`); `ipkUrl`, `ipkHash.sha256`, `ipkSize` and
  `installedSize` must match the exact published IPK bytes. Never publish a manifest that
  points at an unpublished/draft asset.
- The app id `io.github.batjeciftci.openxcloud` is the update key: do not change it after
  release without a major-version migration note. Settings/tokens live in `conf/`
  (`root:jailer`, mode `1770`, shipped in the IPK); never create that directory manually
  on a TV with `mkdir`.
- `release.yml` creates a draft release; publish it before relying on its asset URL.
  CI-built IPKs can have a different hash than a local IPK; regenerate the manifest from
  the published IPK.

## Known footguns

- Do not build third-party ARM code with `-O3`: GCC 12.2 hangs in
  `libdatachannel/src/plihandler.cpp`; use `-O1`/`-O2` (`tools/build-deps.sh` enforces this).
- `tools/make-ipk.sh` writes the ar/tar/gzip with Python for BusyBox `ar` compatibility;
  keep `conf/` as `root:5000` mode `1770`.
- `.local/` contains private handoff notes, TV SSH details and artifacts; never move them
  into tracked files or paste them into issues/PRs.
- Keep changes focused. Do not fix unrelated pre-existing failures; mention them instead.
- For cross-platform work, do not add webOS-only assumptions to shared code or brand copy;
  platform trees may adapt packaging/assets but must reuse the shared identity.
