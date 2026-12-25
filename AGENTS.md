# AGENTS.md - OpenXCloud

Instructions for AI coding agents and contributors working in this repository. If a
tool-specific instruction file exists, this file is the source of truth.

## Project context

OpenXCloud is an **independent, non-commercial hobby/community project** that maximizes
native performance on all smart TVs and devices, including keeping older/less powerful
hardware usable. It is not part of, affiliated with, endorsed by or sponsored by
Microsoft/Xbox, LG/webOS or Samsung/Tizen.
Compatibility references (Xbox Cloud Gaming, Remote Play, webOS) are nominative only.

- First target: LG webOS (C++17 native client, no Chromium).
- Additional target: Samsung Tizen 5.5+ (WASM `.wgt` via Samsung Emscripten 1.39.4.7, EMSS
  media sink; container-built and headless Chromium E2E-verified, real Samsung TV pending).
- Planned target: Android TV/Android; share core/domain logic and brand masters, adapt
  platform/media/input layers per target.
- Source tree: `native-app/` (`core/domain`, `core/ports`, `core/application`, `adapters/`,
  `app/tv/`, `app/{host,preview}/`, `webos/`, `tizen/`, `tools/`, `tests/`, `licenses/`).
- Brand masters: `brand/`; platform-specific app assets: `native-app/webos/app/` and
  `native-app/tizen/app/`.
- Private/local material: `.local/` (gitignored; never commit it).

## Commands

Run from `native-app/` unless noted.

| Purpose | Command |
|---|---|
| Host tests + core boundary check (pure logic; no TV/network) | `./tests/run-host-tests.sh` |
| Render deterministic UI previews (1080p/720p; host only) | `tools/render-ui-preview.sh` |
| Fetch third-party sources | `tools/fetch-deps.sh` |
| Build third-party deps (host / TV / both) | `tools/build-deps.sh host` / `webos` / `all` |
| Cross-build IPK + Homebrew manifest | `tools/build-webos.sh "$(cat ../VERSION)"` |
| Preview IPK with placeholder identity | `tools/build-webos.sh --preview` |
| Install IPK over SSH (dev TV) | `tools/tv-install.sh dist/<app-id>_<version>_arm.ipk` |
| Build signed Tizen 5.5+ WASM `.wgt` (container) | `tools/build-tizen.sh "$(cat ../VERSION)"` |
| Run containerized Tizen WASM E2E (5.5 & 6.5) | `tools/e2e-tizen.sh --all-versions --assert-only` |
| Unified Podman workbench (host, webos/tv, tizen-build, tizen-e2e, tizen-install) | `tools/containers.sh <service> <action>` |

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

## Feedback loop and expensive checks

- Pure protocol/domain/application logic: run the relevant host test binary (or
  `./tests/run-host-tests.sh` when shared tests/check scripts changed). Do not build the webOS
  app for pure logic.
- UI iteration: build and inspect the host preview for only the affected screen/scene/state
  where the harness supports it. Do not run the full 1080p+720p `tools/render-ui-preview.sh`
  set or `tools/build-webos.sh` per tweak.
- Integration gate: host tests, full deterministic UI previews at 1080p and 720p, then the
  webOS cross-build once. Use `tools/build-webos.sh --preview [version]` for placeholder
  identity/preview builds (default next patch after `VERSION` plus UTC preview suffix); release builds keep preview behavior off. Host fixture renders and
  preview builds are development checks only; published verification/reference captures follow
  `docs/DIAGNOSTICS.md` (live TV real catalog data with PII masked).
- TV gate: real hardware only for NDL/SS4S video/audio, evdev/remote input, PiP/lifecycle
  and runtime memory, once per feature/release.
- Do not rerun previews or cross-builds for docs-only edits, and do not rebuild third-party
  dependencies unless their sources or toolchain flags changed.

## Slices and parallel work

- One owner at a time for shared files: `native-app/webos/main_webos.cpp`,
  `native-app/app/tv/tv_app.hpp`, `native-app/adapters/ui/sdl/screens.cpp`,
  `native-app/adapters/ui/sdl/tokens.hpp`,
  `native-app/adapters/ui/sdl/i18n.cpp` and preview identity. Never run parallel workers in
  one checkout.
- Parallelize only in separate worktrees and disjoint paths. Protocol/core parser, filter or
  merge slices can run beside UI or preview/tooling slices once contracts (flags, layout
  constants, labels, scenario schema) are fixed.
- Keep contract-coupled pieces together: layout geometry with draw/hit/diagnostics, parser
  playability with launch guard and UI badge, preview identity with preview fixtures. Split
  `screens.cpp`, `app/tv` shell files and `main_webos.cpp` by screen/feature before parallel UI
  work.
- Keep unrelated review fixes separate from a new feature unless they share files and contract
  ownership; shared-file slices stay sequential.

## Architecture rules

- Keep `core/` pure C++17 (`core/domain`, `core/ports`, `core/application`) with no SDL,
  NDL/SS4S, evdev, curl, OpenSSL, libdatachannel, `nlohmann/json`, filesystem, network or
  POSIX/OS headers; it must compile on a host. Run `tools/check-core-boundaries.sh`
  (CMake `check-core-boundaries`) before finishing core changes.
- Put platform behavior behind adapters: `adapters/protocol/xbox/` (all Xbox wire
  vocabulary, endpoints, parsers), `adapters/transport/webrtc/`, `webos/adapters/`
  (SS4S/NDL sink, capability probe, `cloudgame_active`, Luna/Bluetooth, screenshot,
  `PlatformPort`), `webos/adapters/{evdev,remote}/`, `adapters/ui/sdl/`,
  `adapters/storage/file/`. `app/tv/` is the platform-agnostic TV shell;
  `webos/main_webos.cpp` is the webOS composition root; `tizen/` is the Samsung Tizen 5.5+
  platform group (`main_tizen.cpp`, EMSS sink, window/gamepad/platform ports, patches and
  `tizen/app/` WGT assets); `app/host/` and `app/preview/` are non-shipping host tools. Keep
  platform groups (`webos/`, `tizen/`) behind `core/ports/platform_port.hpp`.
- Follow `docs/HEXAGONAL.md` for implemented boundaries and vocabulary; do not invent a
  second parallel convention. Do not add wire names (`titleId`, `serverId`, `sessionPath`,
  `xgpuweb`, `transferUri`, etc.) to `core/` or UI view models.
- Reuse before reimplementing. Name files/modules after the concrete domain concept, never
  `utils`, `helpers`, `common` or `misc`. Comments only when code does not say it; keep
  them to one concise line.
- C++17 only, `-Wall -Wextra` clean. Do not add dependencies without a pinned version,
  license entry in `native-app/THIRD_PARTY_NOTICES.md` and `native-app/licenses/`, and a
  size check (< 5 MB compressed IPK target).

## C++ and SOLID/DRY rules

- Stay on C++17; do not introduce another implementation language/runtime or rewrite native
  code without a measured bottleneck, toolchain proof and owner approval.
- Keep C++ plain and RAII-first: value semantics by default, const references and
  `std::string_view` for read-only inputs, explicit ownership. No raw owning `new`/`delete` in
  UI/adapters, template metaprogramming, custom allocators, macro tricks, exceptions as
  control flow or iostreams in hot paths. Prefer plain structs and free functions/composition
  over inheritance hierarchies, especially for screens.
- Put each rule in its owning layer: protocol/core owns wire/domain decisions, adapters own
  platform/I/O, screens render and emit intents, composition root wires and owns state. Do
  not add screen-specific branches to shared protocol, artwork or core helpers; follow
  `docs/HEXAGONAL.md`.
- Keep one source of truth for shared knowledge: layout geometry used by draw, hit-testing
  and diagnostics; console/filter metadata tables; i18n labels; playability decided once in
  protocol/core/domain and consumed by UI and launch guards. Do not duplicate index-to-rect
  math, facet logic or badge/launch heuristics in screens or diagnostics.
- DRY shared invariants, not incidental lookalike code. Do not merge similar screens into a
  flag-driven generic renderer; reuse proven helpers and keep page-specific behavior local.
  Keep per-frame allocations, copies and texture retention bounded for webOS 4 (22-texture
  cap); only request hero/featured art where active context needs it.
- Keep pure geometry, scroll, hit-range, filter and parser rules small and host-testable
  where a silent regression is costly. Previews verify representative visual states; tests
  own logic contracts, not individual controls or pixel details.

## Platform and UI rules

- webOS 4.10 ARMv7 (NDL v1, 30 fps cap) and webOS 5+/11.2 (`ndl-webos5`, up to 60 fps) both
  matter. Never regress legacy webOS 4 while improving modern TVs.
- Raw evdev gamepads only (`/dev/input/eventN`); never require `js0` or a fake
  `/proc/bus/input/devices`. Filter ghost/power-off pads and export the first physical pad
  as gamepad 0. Default Controller deadzone is Off (official raw stick axes); 4/8/15% radial
  deadzone stays selectable in Settings.
- `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` (`SDL_WEBOS_CLOUDGAME_ACTIVE`) is set only on webOS
  ≥ 8.3; never on webOS 4.
- All visible UI strings go through `xs::i18n::tr("English source string")`; add
  translations in `i18n.cpp` for supported languages or leave an explicit English fallback.
- Respect theme tokens (contrast, focus ring, rounded cards, spacing). Every screen must be
  navigable with TV remote D-pad + controller D-pad/A/B; verify long translations and
  empty/loading/error states.
- Branding must follow `brand/README.md`: platform-neutral mark, palette and preview ribbon;
  no Xbox/Microsoft/LG/Samsung logos or names in identity assets.

## Security and privacy

- Never commit tokens (`tokens.json`), account names/emails, private IPs, screenshots/logs
  with account data, build outputs (`build/`, `*.ipk`), `third_party/`, `conf/` or `.local/`.
- Screenshots: authoritative verification, reference and README/marketing captures use live TV
  real catalog/library/console/game data with PII removed or masked (gamertag, email, real
  name, Microsoft account IDs, tokens/auth codes, private IPs, MAC/Bluetooth addresses,
  serials/session IDs, personal console names, personal avatar photos). Deterministic host
  fixture renders are development smoke/layout checks only, never final references. Real
  catalog art/titles are allowed after audit; retain a real avatar only when non-personal or
  approved. Keep screenshot refusals (sign-in, pairing, visible raw log overlay) and release
  account-chip masking; redact logs and network addresses before sharing. Third-party/game
  screenshots are nominative reference/UI demonstration only, never project branding or
  store/paid marketing without permission; include attribution/disclaimer. See
  `docs/DIAGNOSTICS.md`.
- Never embed a GitHub token or credentials in the client. Future crash reporting must be
  opt-in and go through a proxy/GitHub App, not a client-side secret.
- Update checking is notify-only in both channels: manual Check for updates plus an automatic
  check (not disableable) at most once per app session after Home is idle with no active
  streaming/PiP session. Release builds read the fixed release Homebrew manifest and select the
  release package id; preview builds read the fixed preview-channel manifest and select the
  preview package id. Never self-download or self-install, never send tokens/account data/device
  IDs/query secrets, and open only the fixed channel page URL (release tag from a validated
  version, or the fixed preview release page), never URLs supplied by remote JSON.
- Report vulnerabilities privately per `SECURITY.md`.

## Versioning, releases and Homebrew

- Branch model is trunk-based on `main`: feature and fix PRs target `main`. Merging app
  changes to `main` runs CI and publishes the rolling OpenXCloud Preview channel (tag
  `preview`); docs-only changes skip ARMv7 builds and preview publishing. Releases are
  immutable `vX.Y.Z` tags on `main`, prepared with
  `native-app/tools/prepare-release.sh <X.Y.Z>`.
- `VERSION`, `native-app/webos/app/appinfo.json` version, `native-app/tizen/app/config.xml`
  version, git tags (`vX.Y.Z`), webOS IPK filename, Tizen `.wgt` filename and Homebrew
  manifest `version` must agree (see `docs/SEMVER.md`). `release.yml` attaches one package
  per platform (webOS `.ipk` + Homebrew assets and signed Tizen `.wgt`) to draft releases.
  Maintainers manage version bumps, tags and releases; feature PRs do not bump versions.
- Update `CHANGELOG.md` under `[Unreleased]` for user-visible changes.
- Homebrew assets live only in the repo-root `homebrew/` directory (`apps.json`, the single
  release manifest, `full_description.html` and `preview_full_description.html`).
  `native-app/dist/` is gitignored build output.
- Both channels keep fixed Homebrew URLs: Stable
  `https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json` and Preview
  `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json`.
- `homebrew/apps.json` uses the webosbrew `HomebrewRepository` schema
  (`{"packages":[...]}` with inline `manifest`); `ipkUrl`, `ipkHash.sha256`, `ipkSize` and
  `installedSize` must match the exact published IPK bytes. Never publish a manifest that
  points at an unpublished/draft asset.
- The app id `io.github.batjeciftci.openxcloud` is the update key: do not change it after
  release without a major-version migration note. Settings/tokens live in `conf/`
  (`root:jailer`, mode `1770`, shipped in the IPK); never create that directory manually
  on a TV with `mkdir`.
- `release.yml` creates a draft release with notes extracted from `CHANGELOG.md`; publish it
  before relying on its asset URL. CI-built IPKs can have a different hash than a local IPK;
  regenerate the manifest from the published IPK.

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
