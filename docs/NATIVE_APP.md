# OpenXCloud developer reference

Native C++17 smart TV client for Xbox Cloud Gaming and Remote Play. No Chromium:
libdatachannel WebRTC, hardware H.264 decode, Opus to PCM audio, SDL2 UI.

- App ids: release `io.github.batjeciftci.openxcloud`; preview
  `io.github.batjeciftci.openxcloud.preview` (`OpenXCloud Preview`); binary `bin/xcloud-native`
- Version: tracked in [`../VERSION`](../VERSION); `1.0.0` is the first stable release
- Targets: webOS 3.5+ ARMv7 (legacy NDL v1 via `ndl-webos4`, 720p30 target), webOS 5+/11.x
  (`ndl-webos5`, up to 1080p60), Samsung Tizen 5.5+ WASM (`.wgt`, EMSS hardware decode,
  Game Mode metadata on 6.5+; container-verified, real Samsung TV pending), and Android &
  Android TV (`minSdk 21` / Android 5.0+ through Android 16, universal 3-ABI `.apk` with
  NDK `AMediaCodec` H.264 sink; container KVM Android TV E2E-verified, physical Android TV
  pending)
- Licence: MIT, forked from TDGalea/xbStreamTV; notices in
  [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and `licenses/`

## Layout

Hexagonal ports and adapters; enforced by `tools/check-core-boundaries.sh` and CMake target
boundaries (see [`docs/HEXAGONAL.md`](../docs/HEXAGONAL.md)).

| Path | Role |
|---|---|
| `core/domain/` | Pure domain types and value objects |
| `core/ports/` | Port interfaces for auth, catalog, session, transport, media, input, platform/gamepad backend, storage, HTTP, clock, log, artwork, diagnostics and updates |
| `core/application/` | Pure use cases and policy: catalog/filter/scroll math, focus/navigation, stream metrics, network/media/settings policy, update decision, toast queue, diagnostics redaction |
| `adapters/protocol/xbox/` | Auth, catalog, artwork, curl HTTP, wire parsers, endpoints, SDP/ICE/control envelopes |
| `adapters/protocol/update/` | Homebrew channel manifest parser and update client |
| `adapters/transport/webrtc/` | libdatachannel stream, data channels, RTP recovery, Opus decoder, session adapter |
| `adapters/platform/posix/` | Clock and log ring |
| `adapters/input/` | Shared controller routing and virtual diagnostics input |
| `webos/adapters/` | webOS SS4S/NDL sink, SDL window, capability/network probes, Luna/Bluetooth, screenshot, `PlatformPort` |
| `webos/adapters/evdev/` | Raw evdev gamepads (`GamepadBackendPort`) |
| `webos/adapters/remote/` | webOS remote/Magic Remote and keyboard scancode mapping |
| `adapters/diagnostics/local/` | Opt-in Unix-socket bridge and sanitized artifacts |
| `adapters/ui/sdl/` | Renderer, theme, screens, icons, i18n, artwork cache |
| `adapters/storage/file/` | Atomic 0600 settings/token files |
| `adapters/fake/` | In-memory test fakes |
| `app/tv/` | Shared platform-agnostic TV shell: app loop, screens, flow and state |
| `app/host/`, `app/preview/` | Desktop protocol client and deterministic UI renderer |
| `webos/` | webOS platform group: `main_webos.cpp`, `CMakeLists.txt`, `toolchain.cmake`, adapters and release assets |
| `webos/app/` | Release manifest and assets staged into the IPK (public icon path unchanged) |
| `tizen/` | Samsung Tizen 5.5+ platform group: `main_tizen.cpp`, `CMakeLists.txt`, `toolchain.cmake`, EMSS sink, window/gamepad/platform adapters, compat headers and patches |
| `tizen/app/` | Tizen WGT manifest (`config.xml`), HTML shell, `platform.js` bridge and icon/logo assets |
| `android/` | Android & Android TV platform group: `main_android.cpp`, `CMakeLists.txt`, NDK `AMediaCodec` sink, JNI/window/gamepad/platform adapters |
| `android/app/` | Android manifest (`AndroidManifest.xml`), Java wrapper, icons, banners and assets |
| `tools/` | Build, packaging, preview, diagnostics and container tooling |

## Build and test

Requirements: CMake >= 3.16, Ninja, Python 3, C++17 compiler; for TV builds the webOS
buildroot toolchain (`arm-webos-linux-gnueabi_sdk-buildroot`, override with `WEBOS_TOOLCHAIN`).
Run from `native-app/`:

```sh
./tests/run-host-tests.sh
./tools/fetch-deps.sh
./tools/build-deps.sh host
./tools/build-deps.sh webos
cmake -S . -B build/host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/host --target xcloud-native-host
./tools/build-webos.sh "$(cat ../VERSION)"
./tools/build-webos.sh --preview
./tools/build-tizen.sh "$(cat ../VERSION)"
./tools/e2e-tizen.sh --all-versions --assert-only
./tools/dev-preview.sh --logs
./tools/dev-preview.sh --watch
./tools/containers.sh host up
./tools/containers.sh host run -- ./tests/run-host-tests.sh
./tools/containers.sh tv up /path/to/firmware.epk
./tools/containers.sh tv preview
./tools/containers.sh tv screenshot
./tools/containers.sh tizen-build build "$(cat ../VERSION)"
./tools/containers.sh tizen-e2e run -- --all-versions --assert-only
./tools/containers.sh tizen-install <TV_IP>
./tools/e2e-beanjar.sh --build --all
./tools/e2e-beanjar.sh --fast --all
./tools/e2e-beanjar.sh --fast --scenario app-sweep
./tools/containers.sh host down && ./tools/containers.sh tv down && ./tools/containers.sh tizen-build down && ./tools/containers.sh tizen-e2e down
```

- Build third-party ARM code with `-O1`/`-O2`, never `-O3`: GCC 12 hangs in
  `libdatachannel/src/plihandler.cpp`.
- `xcloud-native` links static libstdc++/libgcc with `DT_RPATH $ORIGIN/../lib`; bundled SDL2,
  curl, OpenSSL and SS4S modules resolve from `../lib`.
- `tools/make-ipk.sh` writes BusyBox-compatible ar/tar/gzip, derives package metadata from
  staged `appinfo.json`, and ships `conf/` as `root:5000` mode `1770`.
- **Android release signing (`.github/workflows/release.yml`):** official tagged releases
  never sign with an ephemeral key (which breaks in-place Android upgrades). Configure all
  four GitHub repository secrets (`ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASS`,
  `ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASS`) to sign and attach `OpenXCloud_<version>_android.apk`;
  when unset, `release.yml` logs a warning and skips the Android APK attachment so webOS and
  Tizen release artifacts still publish cleanly.
- `.local/` holds private notes, VM state and captures; never commit it.

## Preview builds and channels

- Local preview: `tools/build-webos.sh --preview [version]`. Omitted version uses the next
  patch after `VERSION` (`X.Y.Z` -> `X.Y.(Z+1)`); explicit versions set the numeric base.
  `PREVIEW_BUILD=1` and legacy `<version>-preview` are accepted.
- Preview stages the `.preview` app id/title and the ribbon assets in `tools/preview/` for
  both icons, the monochrome white in-app logo and splash. It compiles `XC_PREVIEW_BUILD=1`
  (placeholder profile/console identity, preview-channel update checks) and draws the
  per-screen `PREVIEW <label>` watermark with separate preview `$HOME/conf`.
- Appinfo/package metadata stays numeric because webOS rejects hyphenated prerelease versions
  in metadata. Suffixes (`-preview-YYYYMMDD-HHMMSS` or `PREVIEW_SUFFIX`) go only in the IPK
  filename and watermark. Release assets, `appinfo.json`, `VERSION` and Homebrew manifests
  stay untouched.
- `tools/make-homebrew.sh` default release mode accepts only
  `io.github.batjeciftci.openxcloud` metadata and rejects `.preview` IPKs. Explicit
  `--preview` accepts only `.preview` IPKs, rejects release IPKs, uses the ribbon preview icon
  and writes `preview_full_description.html` as the description asset.
- `.github/workflows/ci.yml` publishes preview on push to `main` (app changes only) and on
  manual `workflow_dispatch` with `publish_preview` enabled.
  It builds with a CI-only numeric version `<major>.<minor+1>.<run>`, generates the preview
  manifest from repo-root `homebrew/preview_full_description.html` and publishes the IPK,
  description and manifests (manifest last) to the rolling `preview` prerelease, then prunes
  older preview IPKs. Repository `VERSION` and release manifests are never changed. Pull
  requests and docs-only changes are not published.
- Testers add
  `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json` as a second
  Homebrew custom repo. Both Stable
  (`https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json`) and
  Preview (`https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json`)
  Homebrew URLs stay fixed.
- Branch model: trunk-based on `main`, where feature/fix PRs target `main`; merging app
  changes publishes the rolling Preview channel; docs-only changes skip ARMv7 builds and
  preview publishing; releases are immutable `vX.Y.Z` tags on `main` prepared with
  `tools/prepare-release.sh <X.Y.Z>`.
- Homebrew assets live only in repo-root `../homebrew/` (`apps.json`, the single release
  manifest, `full_description.html`, `preview_full_description.html`); generated release
  manifests and `dist/` outputs stay untracked and gitignored.
- `tools/render-preview-icon.py` regenerates the ribbon assets in `tools/preview/` (needs
  Python 3, Pillow and Liberation Sans Bold; generated PNGs are committed).
- `tools/render-ui-preview.sh` renders deterministic 1080p/720p host UI previews from tracked
  fixtures for layout smoke checks only; preview mode defaults to the ribbon logo.
- `tools/dev-preview.sh` wraps incremental preview build, install, launch, optional log pull
  and `--watch`. `tools/containers.sh` provides unified reusable Podman workbenches for
  `host`, `webos`/`tv` (Beanjar), `tizen-build`, `tizen-e2e`, `tizen-install`, `android-build`
  and `android-e2e`; firmware/VM state stays under `.local/`.
- `tools/build-tizen.sh` builds `xcloud-tizen` inside `xc-tizen-build:latest` (Samsung
  Emscripten 1.39.4.7 + Tizen Studio Web CLI 5.6) and packages signed
  `dist/OpenXCloud_<version>_tizen.wgt`. `tools/e2e-tizen.sh` (wrapping `tools/e2e_tizen.py`)
  runs headless Chromium WASM E2E inside `xc-tizen-e2e:latest` against Tizen 5.5 and 6.5
  API shims (debug hooks, optional-only key registration, non-blank WebGL frame, input
  injection and release-mode debug gating). Both run in GitHub Actions CI and Release
  workflows with cached Docker images and `third_party/install-tizen` deps; release tags
  attach one package per platform (webOS `.ipk` + Homebrew assets, Tizen `.wgt`, and Android
  `.apk` when release signing secrets are configured).
- `tools/xc-diag` and `tools/xc-diag-scenario` drive the opt-in diagnostics bridge, including
  `expect`/`log_contains`/`log_absent` assertions and offline `--validate` scenario checks.
  `tools/e2e-beanjar.sh` is the scripted Beanjar preview harness (cold/warm setup, `--fast`
  assertion-only scenario loop, persistent guest diagnostics relay, `.local/e2e/<run>/`
  artifacts and cleanup). On the TCG Beanjar webOS 4.10.2 workbench the warm assertion-only
  loop measured ~8 s for `app-sweep` and ~14 s for all deterministic scenarios, with cold VM
  boot, preview install and first app launch separate; webOS 3.9.3 runs the same deterministic
  scenarios against `ndl-webos4`; see
  [`docs/DIAGNOSTICS.md`](../docs/DIAGNOSTICS.md).

Dependency provenance: libdatachannel v0.25.0, SS4S @ `dfba721`, Opus v1.5.2,
webosbrew/SDL-webOS 2.30.12-webos.5, stb, Nayuki qrcodegen v1.8.0, Mozilla CA certificate
bundle (MPL-2.0).

HTTPS on webOS uses the bundled `ca-certificates.crt` in the app root (`../ca-certificates.crt`
relative to `bin/xcloud-native`, with `CA_BUNDLE_SRC` overriding the host source at staging
time), then `$HOME` and system stores.

## Protocol notes

### Auth and tokens

- Device code flow at `login.microsoftonline.com/consumers/oauth2/v2.0/devicecode` with public
  client `1f907974-e22b-4810-a9de-d9647380c97e` (override `XS_CLIENT_ID`); poll token endpoint;
  handle `authorization_pending`, `slow_down` (+5 s), `expired_token`. Persist rotated refresh
  tokens atomically in `conf/tokens.json` (0600, temp+fsync+rename).
- Authenticate to XBL/XSTS for `http://gssv.xboxlive.com/`. Keep and merge both `xgpuweb` and
  `xgpuwebf2p` offerings; Remote Play uses the `xhome` token. Region changes drop cached cloud
  tokens on next login unless a live session pins them. Optional `Bypass region lock` sends
  a fixed country IP in `X-Forwarded-For` only on the two cloud offering login requests (never
  xHome, XSTS, profile, token, catalog, artwork or update requests); the applied code persists
  in `conf/tokens.json` and the default `Off` sends no header. In already-supported regions
  Xbox may ignore the spoofed IP for server-region selection. Missing, null or mistyped XSTS/
  profile/offering fields are treated as non-fatal; Remote Play-only accounts sign in without
  cloud access and can unlock cloud with the bypass after refresh.
- Long Play Token on `ReadyToConnect`: scope
  `service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN`, then
  `POST {session}/connect {"userToken":"<lpt>"}`.

### Catalog and sessions

- `GET {base}/v2/titles` per offering token (`Authorization: Bearer`, `X-Gssv-Client:
  XboxComBrowser`). Parse `titleId`, product/name fallbacks, badges, explicit cloud flags and
  account cloud access (`hasEntitlement`, `isFreeInStore`, recognized `userPrograms` paths);
  static Game Pass membership alone is not cloud playable. Dedupe, sort, best-effort wait time.
- Start cloud session: `POST {base}/v5/sessions/cloud/play` with `titleId`, locale, timezone,
  device profile (`android` 720p, `windows` 1080p, opt-in `tizen` 1080p HQ) and settings.
  Remote Play: `POST {xhomeBase}/v5/sessions/home/play` with `serverId` and empty `titleId`;
  consoles come from `GET {xhomeBase}/v6/servers/home`.
- Poll `{session}/state` every 1 s; handle `Provisioning`, `WaitingForResources`,
  `ReadyToConnect` (LPT connect), `Provisioned`, `Failed`; max 300 s, cancellable. Follow
  `transferUri`; read keepalive interval from `/configuration`; `POST {session}/keepalive`;
  `DELETE {session}` on stop/exit/failure.
- One active session at a time. Re-selecting the same target resumes it without a new
  backend session; a different target stops the old session cleanly before starting.

### WebRTC, media and input

- libdatachannel with public STUN (Google/Cloudflare). Post SDP offer to `{session}/sdp` with
  chat/control/input/message channel versions; V2 `unreliableinput`/`reliableinput` channels
  and input max version 10 are offered only when `/configuration` advertises
  `inputConfiguration.useUnreliableInput`, otherwise legacy `input` offers max version 8.
  Explicit cap patches `b=AS:<kbps>`. Video: H.264 PT 99/101/103 plus RTX pairs; Main
  preferred at 60 fps, Baseline fallback.
- Post local ICE candidates as JSON; poll remote candidates from `{session}/ice`. IPv6-first
  ordering keeps IPv4 fallback; Remote Play appends `/configuration`
  `offeringSettings.serverDetails` console addresses; expand xHome Teredo candidates to
  embedded IPv4 hosts.
- Remote Play sends post-authorization `VideoPreference` and `userRequestedResolutionUpdate`
  control messages for the active stream size.
- Media path: H.264 RTP depacketizer, RTP NACK/RTX/PLI recovery with bounded maps, paused
  background gate, Opus decoder to PCM, SS4S/NDL hardware decode. The decoder opens on the
  first keyframe and is closed or reloaded only for required platform fallback (audio-open
  fallback or stream end); it never polls or reopens for client-side latency catch-up.
- Adaptive bitrate feedback: Auto uses the Xbox profile ceilings, 1080p60 up to 21 Mbit/s
  (wired and Wi-Fi, Wi-Fi starting at 12 Mbit/s), opt-in 1440p up to 30 Mbit/s (wired and
  Wi-Fi, Wi-Fi starting at 15 Mbit/s), and legacy 720p30 15 Mbit/s Ethernet/unknown or
  12 Mbit/s Wi-Fi. Active 1 s windows with at least 4 lost packets and 2% loss cut the cap
  10%, delivery gaps above 100 ms max or 40 ms p95 cut 15%, and three clean windows ramp 10%
  (minimum 250 kbit/s) toward the ceiling, bounded by a 4 Mbit/s floor (6 Mbit/s on
  1080p60/1440p). Explicit user caps, including 3/2/1 Mbit/s, are a hard maximum: feedback may
  lower below them but never above, and the floor is clamped to the manual cap so low caps are
  never lifted. Every cap is sent as REMB; only an explicit user cap also patches `b=AS`. The
  service decides the actual bitrate.
- Data channels: message handshake (`Handshake`/`HandshakeAck`), control
  `authorizationRequest`/`gamepadChanged`, and system UI/install/orientation/touch/capability/
  dimension envelopes. Input reports carry stream-relative timestamps and both modes send a
  current-state keepalive every 500 ms when unchanged; after the bounded retransmit budget a
  V2 keepalive sends a fresh frame. V2 input sends metadata on `reliableinput` and
  change-driven, transition-counted gamepad frames immediately on `unreliableinput` with
  server frame acks (retries at 16 ms). Input sends have no byte-size
  bufferedAmount threshold: any existing libdatachannel queued backlog (`bufferedAmount > 0`)
  defers new messages, V2 preserves button/trigger/mask edges while coalescing stale
  intermediate analog stick states and cumulative transition counters, legacy ordered input
  trims stale history only under sustained backpressure, and recovery sends current/recent
  state once. Closed sends retry at the closed-channel interval; queued/backpressure/stale-drop
  counters appear in stream stats, the debug line and rate-limited warnings. Bytes already
  accepted by usrsctp but unacknowledged are invisible to libdatachannel. Legacy `input` is
  the ordered, change-driven fallback that sends changed per-pad snapshots in arrival order.
- Input: raw `/dev/input/eventN` only; capability-based discovery, up to four pads, hotplug,
  ghost-pad filtering, `SYN_DROPPED` resync, Chromium joydev center/flat stick mapping
  (including kernel `flat`), official trigger/physicality mapping and idle settle, optional
  radial deadzone (default Off = official raw axes), legacy webOS HID remap, remote scancodes to
  semantic actions and PlayStation prompt detection.
- SS4S/NDL loads `ndl-webos4` (webOS 3.5-4.x) or `ndl-webos5` (webOS 5+) at runtime; 2017
  `m16p` SoC direct NDL audio stays disabled by SS4S. PiP moves the hardware plane via
  `NDL_DirectVideoSetArea`; fallback pauses the stream. Background pauses media/RTCP and
  cap sends while keepalive continues; resume reapplies the current cap and requests one keyframe.

### UI, settings and platform rules

- Screens: SignIn, Busy, Home, Library, Consoles, Guide, Profile, Settings, Pair, Error,
  Streaming overlays/HUD/logs, idle warning and PiP. Library includes inline search, keyboard,
  multi-select AND filters and vertical card scroll.
- Localization: all visible strings use `xs::i18n::tr("English source")`; languages `en`,
  `nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`, with English fallback.
- Settings (`conf/settings.json`, atomic JSON): video quality/frame rate/bitrate/codec/audio
  buffer, cloud region, region-lock bypass (`Off`, `Brazil`, `Japan`, `Korea`, `Poland`,
  `United States`), IPv6, stream language, HUD/logs, controller layout/deadzone (default
  Off matches the official raw axes; 4/8/15% optional) and
  update checks. Automatic update checks run at most once per session after Home is idle in
  both channels, never open dialogs and toast once per version. Release builds read the fixed
  release manifest and release id; preview builds read the fixed preview manifest and preview
  id. They open only the fixed channel page URL and never download or install.
- Navigation: Guide/brand button, centered Home/Consoles/Library header, controllers and
  profile avatar. LB/RB cycles header/categories; Back closes overlays/returns; Search rows
  open Library search with keyboard focus.
- Platform rules: webOS 3.5-4 uses NDL v1 with a 720p30 legacy target; webOS 5+ up to 60 fps;
  `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` only on webOS >= 8.3 while streaming; in-app Bluetooth2
  pairing only on webOS 4.x (webOS 3.x has no bluetooth2 Luna service).
- Profile/UI never shows the Microsoft account email; use gamertag, display name, real name
  and gamerpic. Cloud playability is decided once in core and drives shelves, badges and
  launch guards.
- Logging is opt-in (`conf/debug` or `XS_DEBUG=1`): `/tmp/xcloud-native.log` plus the local
  Unix-socket diagnostics bridge on `$HOME/conf/diagnostics.sock` (mode 0600). It offers
  sanitized state/logs, semantic automation, exclusive leases, rate limits, panic/resume and
  redacted screenshots; never expose it on TCP/LAN. See `docs/DIAGNOSTICS.md`.

## Verification

```sh
cd native-app && ./tests/run-host-tests.sh
```

Host tests cover protocol parsing, catalog/filter/scroll logic, focus/navigation, session
state, media/network policy, preview identity, input mapping, diagnostics redaction/CLI,
update decision/manifest parsing, packaging identity and release tooling.
`tools/check-core-boundaries.sh`
enforces core purity. Cross-builds produce the IPK under `dist/`. TV behavior (NDL, evdev,
Bluetooth2, SDL lifecycle) must be verified on a TV or reported as not device-tested. webOS
3.9.3 is container-verified in Beanjar for install, diagnostics, deterministic scenarios and a
live cloud stream on `ndl-webos4` video/audio; webOS 3.5 hardware, webOS 4.10.2 and
current-release real-TV verification remain release gates. webOS 11.2.0 on LG OLED65G45LW is
verified for install, catalog, cloud/Remote Play, controllers and overlays.
