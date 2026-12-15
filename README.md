<p align="center"><img src="brand/openxcloud-app-icon-512.png" alt="OpenXCloud app icon" width="96" height="96"></p>

# OpenXCloud

Native cloud gaming and console-streaming client for smart TVs, written in C++17 with a
controller-first, remote-friendly interface. It speaks the Xbox Cloud Gaming and Remote
Play protocols directly (WebRTC, hardware video decode) without a browser or Chromium.

> Working name: **OpenXCloud** (availability checked — see [`PROJECT_NAME.md`](docs/PROJECT_NAME.md)).
> **Independent hobby/community project** to maximize native performance on smart TVs and
> other devices, including keeping older/less powerful hardware usable. Not affiliated
> with, endorsed by, sponsored by, or part of
> Microsoft/Xbox, LG/webOS or Samsung/Tizen. Xbox and xCloud are trademarks of the
> Microsoft group of companies; webOS is a trademark of LG Electronics; Tizen is a
> trademark of Samsung Electronics.

| | |
|---|---|
| **Status** | First public pre-release `0.1.0` (see [`VERSION`](VERSION) and [`CHANGELOG.md`](CHANGELOG.md)); `1.0.0` is the first stable release once legacy webOS 4 TV verification completes |
| **Platforms** | LG webOS 4.x ARMv7 (primary), modern webOS 5+ (NDL v2 path); Tizen and Android planned |
| **License** | MIT (inherited from TDGalea/xbStreamTV) — see [`LICENSE`](LICENSE) and [`LICENSE-NOTE.md`](LICENSE-NOTE.md) |
| **Tests** | Host unit tests: 103 checks, 0 failures (`native-app/tests/run-host-tests.sh`) |

## Features

- **Cloud gaming** — device-code Microsoft sign-in, merged Game Pass / free-to-play /
  owned catalog (thousands of titles), search with on-screen QWERTY keyboard, filters
  (All / Game Pass / Free to play / Owned), badges (GAME PASS, FREE, OWNED, EARLY ACCESS).
- **Remote Play (console streaming)** — linked Xbox consoles listed from the account and
  streamed directly (xHome), verified at 1080p60 on a Series S.
- **Xbox-style dark UI** — top tabs (Cloud games / Consoles / Search), spotlight hero tile,
  cover grid with lazy artwork loading and an LRU texture cache, account/controller pill,
  controller and TV-remote button hints.
- **Settings** — video quality 720p/1080p, frame rate Auto/60/30 (30 capped on webOS 4),
  max bitrate, audio buffer, stream language, Performance HUD, controller pairing entry on
  legacy webOS, restore defaults; persisted as JSON in the app's `conf/`.
- **Performance HUD** — live fps, Mbit/s, decoded frames/errors, audio drops, RTP
  loss/recovery/NACKs.
- **Controller and Magic Remote first** — raw evdev gamepad support (DualSense, DualShock 4,
  Xbox, Switch, 8BitDo, generic), hotplug, UI navigation with A/B/D-pad/LB/RB; TV remote
  D-pad/OK/Back/color keys/CH+/CH-; logical focus order is explicit and visible.
- **Localization** — English (default), Dutch, Turkish, French, German, Spanish,
  Italian, Portuguese, Polish, Russian (Japanese if feasible), with English fallback.
- **Procedural visuals and accessibility** — generated cover/card placeholders with
  gradients and shading (no external images), WCAG AA contrast tokens, visible focus rings,
  and consistent rounded cards.
- **Legacy fallback** — for unmodified webOS 4.10 TVs without the native runtime, the
  earlier Chromium-kiosk prototype notes were moved to local private notes; the native
  client is the primary deliverable.

## Installation

Requirements: an LG webOS TV with Homebrew Channel / Developer Mode, or a rooted webOS 4
TV for the legacy path. The native IPK does **not** require root (`rootRequired: false`).

### Homebrew Channel (recommended)

1. Root/Developer Mode the TV and install webOS Homebrew Channel.
2. Add the project's Homebrew repository URL (a JSON manifest matching the webosbrew
   schema) as a custom repo, or install the IPK directly through Homebrew Channel's
   "Install from URL":

   ```text
   https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json
   ```

   This short URL always serves the `apps.json` asset attached to the latest published
   release.
3. Install **OpenXCloud**; update via Homebrew Channel when a new version appears in
   `apps.json`.

### Manual IPK

1. Download `io.github.batjeciftci.openxcloud_<version>_arm.ipk` from the GitHub Release.
2. Copy it to the TV (Homebrew Channel → Install from URL, or `luna-send` developer
   install via Dev Manager).
3. Launch the app and complete the device-code sign-in shown on screen
   (`microsoft.com/link` on a phone/PC).

The Homebrew manifest is `homebrew/apps.json` (also attached to every release as
`apps.json`); every release updates `version`, `ipkUrl`, `ipkHash.sha256`, `ipkSize`, and
`installedSize` (procedure in [`SEMVER.md`](SEMVER.md)). Pre-1.0 prototypes used the app
id `com.xboxcloud.native` and title "Xbox Cloud Native"; the public release uses the fresh
identity, so uninstall the prototype before installing if you had it (settings/tokens are
not migrated).

For TV-specific legacy webOS 4.10 notes, see `native-app/README.md`.

## Build

Requirements:

- CMake ≥ 3.16 + Ninja, Python 3, C++17 host compiler (host tests only need `clang++`/`g++`).
- For webOS cross-builds: openlgtv/buildroot-nc4 toolchain
  (`arm-webos-linux-gnueabi_sdk-buildroot`, unpacked and `relocate-sdk.sh` run); override
  the path with `WEBOS_TOOLCHAIN`.
- Network access to fetch third-party sources (`native-app/tools/fetch-deps.sh`).

All commands below run from `native-app/` unless noted.

```sh
# Host unit tests (cloud model, input state, etc.)
tests/run-host-tests.sh

# Fetch third-party dependencies + build them for webOS, then cross-build the IPK
tools/fetch-deps.sh
tools/build-deps.sh webos
tools/build-webos.sh "$(cat ../VERSION)"     # -> dist/<app-id>_<version>_arm.ipk, dist/apps.json
```

Build notes:

- Third-party libraries must be compiled with `-O1`/`-O2`, never `-O3` (GCC 12 ARM hangs in
  `plihandler.cpp` at `-O3`; `tools/build-deps.sh` enforces `-O1`).
- The app binary is linked with static `libstdc++`/`libgcc`, `-Wl,--gc-sections`, and
  RPATH `$ORIGIN/../lib`; bundled libs cover all non-system `DT_NEEDED` entries and the
  target glibc ceiling (GLIBC_2.7 vs glibc 2.24 on webOS 4.10).
- `tools/make-homebrew.sh` accepts the real IPK URL base as its third argument; never
  publish `github.com/batjeciftci/openxcloud` URLs.
- CI (`.github/workflows/ci.yml`) runs host tests and a cross-build; the release workflow
  builds tag artifacts and opens a draft release.

## Architecture summary

C++17, single native binary, no Chromium. Pure protocol/domain logic is separated from
platform code so it can be host-tested and reused on other TV platforms.

| Layer | Location | Role |
|---|---|---|
| Pure model | `native-app/tv/src/cloud_model.*`, `input_state.hpp` | Titles/catalog parsing, wait/queue/failure text, session request bodies, URL resolution, gamepad state; no OS calls. |
| Protocol / services | `native-app/tv/src/auth.*`, `catalog.*`, `stream.*`, `http.*`, `rtp_recovery.*`, `audio_decoder.*` | MSA device code + XBL/XSTS tokens, catalog, cloud/xHome session REST, SDP/ICE over libdatachannel, data-channel input, RTP recovery, Opus→PCM. |
| Platform adapters | `native-app/tv/src/input_evdev.*`, `ui.*`, `main_webos.cpp`, bundled SS4S/NDL + SDL2-webOS | Raw evdev gamepads, SDL2 UI/window, NDL hardware video/audio, webOS lifecycle and `cloudgame_active`. |
| UI | `native-app/tv/src/screens.*`, `ui.*`, `artwork.*`, `i18n.*` | Screens, procedural artwork, theme/accessibility tokens, translation table. |

The target structure and the domain vocabulary (Games, Consoles, Sessions, Game Pass,
Recently Played) are specified in [`HEXAGONAL.md`](HEXAGONAL.md). Protocol details are in
`native-app/README.md`.

### Internationalization (i18n)

- API (`xs::i18n`, declared in `i18n.hpp`): `void set_language(const std::string &code)`
  and `const char *tr(const char *english)`. English source strings are the keys;
  untranslated strings fall back to English. The i18n module stores nothing; the caller
  persists the language setting and applies the TV locale at startup.
- Language codes: `en` (default), `nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`
  (and `ja` if feasible). All user-visible strings in `screens.cpp` go through
  `i18n::tr(...)`; new strings must be added to the translation table in `i18n.cpp` for
  every supported language (or explicitly left English with a note).
- Layout must tolerate longer translations (ellipsis, wrapping, focus width).

### Accessibility and visual tokens

- Text contrast meets WCAG 2.1 AA (≥ 4.5:1 for normal text, ≥ 3:1 for large text and UI
  controls); palette tokens live with the UI theme rather than ad-hoc colors.
- Every interactive element has a clearly visible focus state (contrast + thickness token),
  reachable with TV remote D-pad, Magic Remote arrows/OK, and controller D-pad/A/B.
- Rounded cards everywhere (consistent radius/padding tokens); procedural fallbacks use
  gradients/shading instead of missing-image artifacts; focus and labels remain legible in
  all languages.

## Platforms roadmap

| Platform | Status | Notes |
|---|---|---|
| **LG webOS 4.x (ARMv7, NDL v1)** | Primary target; cross-built, host-tested; legacy TV end-to-end verification is the release gate | 720p/1080p up to 30 fps on legacy NDL; raw evdev gamepads; in-app Bluetooth pairing for webOS < 5 (untested on legacy hardware). |
| **LG webOS 5+ / 8.3+ / 24 (NDL v2, C4)** | Verified on LG OLED65G45LW (webOS 11.2.0) at 1080p60 and 720p60; aarch64 build/NDL v2 HDR path planned | Uses `ndl-webos5`/esplayer path, native Bluetooth pairing, `cloudgame_active` on webOS 8.3+. |
| **Samsung Tizen** | Planned | New `tizen/` adapters (media sink, input, app lifecycle); reuse core/domain/ports and UI rendering. |
| **Android TV / Android** | Planned | New `android/` adapters (MediaCodec video sink, AudioTrack/OpenSL, Android input); reuse core/domain/ports. |
| **Desktop host** | Development/test only | Host tests and UI preview; no shipping desktop client. |

## Credits and licenses

Forked from [TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV) (MIT, © 2026
TDGalea), which builds on protocol work from Greenlight / xbox-xcloud-player / xal-node
(unknownskl), Moonlight for webOS, and the xCloud streaming community. Browser codec
install and legacy path notes reference webosbrew and the WebOS-Chromium project.

Bundled third-party software and licenses: libdatachannel (MPL-2.0, with usrsctp/libSRTP/
plog), SS4S (LGPL-3.0), SDL2-webOS (zlib), Opus (BSD-3-Clause), curl, OpenSSL, nlohmann/json,
stb, Nayuki QR Code generator, GCC runtime libraries. Full notices and texts:
`native-app/THIRD_PARTY_NOTICES.md` and `native-app/licenses/` (also shipped inside the
IPK). No fonts are bundled; system TV fonts are used.

## Contributing and security

See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
Please report security issues privately as described in [`SECURITY.md`](SECURITY.md) —
never in a public issue. Do not paste tokens, account names, or private IPs into issues;
redact logs and screenshots.
