<p align="center"><img src="brand/openxcloud-app-icon-512.png" alt="OpenXCloud app icon" width="128" height="128"></p>

<h1 align="center">OpenXCloud</h1>

<p align="center"><b>Cloud gaming, natively. Xbox Cloud Gaming and Remote Play on LG webOS in pure C++17, zero Chromium, from 2017 ARMv7 sets to modern OLED.</b></p>

<p align="center">
  <a href="LICENSE"><img alt="MIT licence" src="https://img.shields.io/badge/licence-MIT-2ea44f.svg"></a>
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg">
  <img alt="webOS 3.5 to 11.x" src="https://img.shields.io/badge/webOS-3.5%20to%2011.x-0B1115.svg">
  <img alt="No Chromium" src="https://img.shields.io/badge/Chromium-none-2ea44f.svg">
  <img alt="0% telemetry" src="https://img.shields.io/badge/telemetry-0%25-2ea44f.svg">
  <img alt="Under 5 MB IPK" src="https://img.shields.io/badge/IPK-%3C%205%20MB-0B1115.svg">
</p>

Most TV streaming clients ship a browser engine to a television with a 1 GHz ARMv7 core and
call it an app. OpenXCloud skips the browser. It is a pure C++17 webOS native client built on
SDL2 that speaks WebRTC directly through libdatachannel, decodes H.264 on the TV's hardware
decoder through NDL/SS4S, plays Opus audio, and reads raw Linux evdev controllers. The entire
IPK is **~4.5 MB** (under the 5 MB target), with no Chromium, Electron or
JavaScript runtime anywhere in the binary. One native codebase targets legacy webOS 3.5-4.x
ARMv7 sets (container-verified on 3.9.3; real-TV verification pending) alongside modern webOS
5+ and 11.x OLEDs.

> **Status:** public preview. Verified on LG OLED65G45LW (webOS 11.2.0). Legacy webOS
> 3.9.3 is container-verified in Beanjar (ndl-webos4, 720p30 target, diagnostics and live cloud
> stream); real-TV verification for webOS 3.5-4.10.2 and the remaining 1.0.0 exit criteria are
> still pending.

## Real TVs, Real Pixels

| Home | Library |
|:---:|:---:|
| [![OpenXCloud Home with catalog hero, Jump back in cards and console row](docs/screenshots/home.webp)](docs/screenshots/home.webp) | [![OpenXCloud Library with search results and cover grid](docs/screenshots/library-search.webp)](docs/screenshots/library-search.webp) |
| **Home**: catalog hero, Jump back in row and linked consoles | **Library**: inline search, filters and cover grid |
| [![OpenXCloud Consoles screen with linked console](docs/screenshots/consoles.webp)](docs/screenshots/consoles.webp) | [![OpenXCloud Settings screen with video controls](docs/screenshots/settings-video.webp)](docs/screenshots/settings-video.webp) |
| **Consoles**: Remote Play cards and console status | **Settings**: video, audio and streaming controls |

Captured on LG OLED65G45LW (webOS 11.2.0) with real catalog data and preview placeholders.
[More screenshots](docs/SCREENSHOTS.md).

### GTA VI Remote Play Over xHome

| | |
|:---:|:---:|
| [![OpenXCloud Home with Grand Theft Auto VI artwork, Jump back in cards and Living Room console](docs/screenshots/gta6-home.webp)](docs/screenshots/gta6-home.webp) | [![OpenXCloud Consoles screen with linked Living Room Xbox Series S console](docs/screenshots/gta6-consoles.webp)](docs/screenshots/gta6-consoles.webp) |
| **Home**: Grand Theft Auto VI artwork, Jump back in cards and linked Living Room console | **Consoles**: Living Room Xbox Series S with Remote play |
| [![OpenXCloud Home with Grand Theft Auto VI playing live in the floating PiP window](docs/screenshots/gta6-pip-home.webp)](docs/screenshots/gta6-pip-home.webp) | [![Live GTA VI Remote Play gameplay at the twilight gas station](docs/screenshots/gta6-remote-play-01.webp)](docs/screenshots/gta6-remote-play-01.webp) |
| **PiP**: Home browsing while Grand Theft Auto VI plays live in the floating PiP window | **Remote Play**: twilight gas-station opening |
| [![Live GTA VI Remote Play cinematic close-up at the gas station](docs/screenshots/gta6-remote-play-02.webp)](docs/screenshots/gta6-remote-play-02.webp) | [![Live GTA VI Remote Play gameplay walking past the gas pumps](docs/screenshots/gta6-remote-play-03.webp)](docs/screenshots/gta6-remote-play-03.webp) |
| **Remote Play**: cinematic close-up at the gas station | **Remote Play**: walking past the pumps |

Captured on the Beanjar LG webOS 4.10.2 TV VM (55SM9000PUA) from a local clean
release-branded OpenXCloud capture build with live catalog and Remote Play data, preview
placeholder identity (`Alex Example`, `Player#1234`, `Living Room`) and a non-personal
cartoon burger avatar. All six captures were audited for PII and show no preview watermark,
ribbon, tokens, account data, private IPs, device addresses or session IDs. Grand Theft
Auto VI and its artwork and footage belong to their owners: these images are UI demonstration
and reference only, not OpenXCloud branding, store art or paid marketing without permission.
OpenXCloud is an independent, non-commercial project.
[Capture provenance and all screenshots](docs/SCREENSHOTS.md#gta-vi-remote-play-gallery).

## Built Like a Console App, Not a Web Page

- **No browser tax.** C++17, SDL2, libdatachannel WebRTC, Opus audio and direct NDL/SS4S
  hardware H.264 decode. Zero Chromium, Electron or browser runtime in the package.
- **Instant Home from a bounded snapshot.** A versioned, atomic local snapshot
  (`conf/cache/startup.json` plus a separate avatar file) publishes the profile, catalog and
  linked consoles before any network call returns, then refreshes in the background with a
  non-intrusive `Refreshing Home...` state. Rejected sign-in clears it; transient network
  errors keep cached Home usable.
- **Media work stays off the receive thread.** The DTLS/SCTP receive callback only enqueues
  raw RTP/RTCP. Separate video RTP, audio media and video media workers handle recovery,
  depacketization, inspection and sink feeding behind tightly bounded queues (8 video frames /
  4 MiB, 32 audio packets / 256 KiB) and fixed sequence-indexed RTP recovery rings, so a slow
  NACK, Opus decode or hardware feed cannot stall incoming packets, acknowledgements or input.
- **ARMv7 builds at `-O2`.** The webOS app and its ARMv7 third-party libraries (`libopus`,
  `libdatachannel`) compile at `-O2` instead of `-O1`/`MinSizeRel`, keeping legacy hardware
  responsive without giving up native code generation.
- **Controller math from the official raw axes.** Stick normalization follows Chromium joydev
  center/flat slope math with kernel `flat` threaded through `EVIOCGABS`; deadzone defaults to
  Off (raw axes, optional 4/8/15% radial deadzone), analog reports coalesce while discrete
  button edges stay ordered, and unacknowledged reports retry with a bounded count.
- **Floating PiP while you browse.** Keep a live stream in the PiP window and move through
  Home, Library or Consoles without tearing down the session.
- **A TV shell that behaves like one.** Home, Library, Consoles, Guide, Profile and Settings,
  navigable by TV remote, Magic Remote or controller, with 10 languages (English, Dutch,
  Turkish, French, German, Spanish, Italian, Portuguese, Polish, Russian).
- **A catalog that keeps up.** Merged catalog with instant inline search, multi-select filters,
  playability badges, cached cover art and lookahead prefetch.
- **Two channels, one TV.** Stable and Preview install side by side: `OpenXCloud` and
  `OpenXCloud Preview` use separate app IDs and isolated `conf/` storage, so test builds never
  touch release tokens or settings.

## By the Numbers

| Area | What ships |
|---|---|
| Language | C++17, `-Wall -Wextra` clean, pure `core/` domain with platform adapters |
| UI | SDL2 native shell, 10 languages, remote and controller navigation, floating PiP |
| Video | Hardware H.264 decode through NDL/SS4S: `ndl-webos4` 720p30 legacy path, `ndl-webos5` up to 1080p60 |
| Audio | Opus, software decoded off the UI and receive threads |
| Transport | libdatachannel WebRTC for Xbox Cloud Gaming and Remote Play over xHome |
| Input | Raw Linux evdev pads (DualSense, DS4, Xbox, Switch, third-party), TV and Magic Remote |
| Package size | ~4.5 MB (under the 5 MB target) |
| Telemetry | 0%: no backend, no analytics, no crash reporting |
| Storage | App-private `conf/` for tokens, settings and the bounded Home startup snapshot |
| Targets | LG webOS 5+/11.x verified, webOS 3.5-4.x legacy target (3.9.3 Beanjar-verified, real-TV pending); Samsung Tizen 5.5+ WASM `.wgt` (container-built & E2E-verified, real-TV pending); Android TV planned on shared core |
| Distribution | Stable and Preview Homebrew channels, installable side by side |

## Install in Two Minutes

An Xbox/Microsoft account with access to Xbox Cloud Gaming and/or Remote Play is required.
Sign-in uses the device code shown on the TV at `microsoft.com/link`.

### Homebrew Channel (recommended)

| Channel | Installs | Custom Homebrew repo URL |
|---|---|---|
| Stable (`main`, `v*` releases) | OpenXCloud | `https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json` |
| Preview (`main` app changes) | OpenXCloud Preview | `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json` |

1. Install webOS Homebrew Channel on the TV (Developer Mode, or a rooted legacy webOS TV).
   The IPK does not require root.
2. Add the Stable URL, the Preview URL, or both as custom Homebrew repositories.
3. Install **OpenXCloud** for stable releases or **OpenXCloud Preview** for test builds, then
   launch the app.

Both channels can be installed side by side. `OpenXCloud Preview` uses its own app id
(`io.github.batjeciftci.openxcloud.preview`), ribbon assets, watermark and isolated
settings/data. It updates when app changes merge to `main` (or a manual Preview publish is
dispatched) and never changes release version files or manifests. Both Stable and Preview
Homebrew URLs stay fixed. Use only the URLs above; the tracked `homebrew/apps.json` is a
release build input, not a live preview manifest. See [docs/SEMVER.md](docs/SEMVER.md).

### Manual IPK

Download `io.github.batjeciftci.openxcloud_<version>_arm.ipk` from a GitHub Release and install
it through Homebrew Channel, webOS Dev Manager or `luna-send`.

### Samsung Tizen 5.5+ (WASM .wgt)

Download `OpenXCloud_<version>_tizen.wgt` from a GitHub Release. On a 2020+ Samsung TV
(Tizen 5.5+):

1. Open **Apps**, press `12345` on the remote to enable **Developer Mode**, enter your PC's
   IP address as the host PC IP, and reboot the TV.
2. Install the signed widget over `sdb`:
   - Directly: `sdb connect <TV_IP>:26101 && tizen install -n OpenXCloud_<version>_tizen.wgt -s <TV_IP>:26101 -- <dir>`
   - Or using the repository container helper from `native-app/`:
     `./tools/containers.sh tizen-install <TV_IP> dist/OpenXCloud_<version>_tizen.wgt`

Tizen 3.0-5.0 is not supported (no WASM Player/Sockets). Real Samsung TV hardware
verification is still pending.

## From 2017 ARMv7 to Modern OLED

| Platform | Status | Notes |
|---|---|---|
| LG webOS 3.5-4.x (ARMv7) | Legacy target (720p30, NDL v1) | Container-verified on webOS 3.9.3 (`ndl-webos4` video/audio and live cloud stream in Beanjar); real-TV verification pending, webOS 3.5 hardware untested. In-app Bluetooth2 pairing on webOS 4.x only; 2017 `m16p` SoC direct NDL audio is disabled by SS4S (use `m16plite` or later) |
| LG webOS 5+ / 11.x | Verified on LG OLED65G45LW (webOS 11.2.0) | `ndl-webos5`, up to 1080p60, cloud game active hint on webOS 8.3+ |
| Samsung Tizen 5.5+ (2020+) | Preview (WASM .wgt, EMSS hardware decode) | Container-verified .wgt build and headless Chromium WASM E2E for Tizen 5.5 and 6.5 (Game Mode metadata on 6.5+); real Samsung TV verification pending. Tizen 3.0-5.0 is not supported (no WASM Player/Sockets). |
| Android TV / Android | Planned | Shared core; platform media/input adapters needed |

## Zero Telemetry, Zero Middlemen

OpenXCloud has no backend, analytics, telemetry or crash reporting. Signing out deletes saved
credentials from the app's private `conf/` directory.

- Authentication, catalog, artwork, cloud streams and Remote Play connect to Microsoft/Xbox
  endpoints.
- Remote Play WebRTC uses public STUN servers (Google and Cloudflare).
- Update checks read the fixed manifest for the installed channel (release or preview) from
  GitHub and send no account data or device identifiers. Both channels check automatically once
  per session after Home is idle and update through Homebrew Channel. Update checks are
  notify-only and never self-install.
- Debug logging and the local diagnostics bridge are opt-in (`conf/debug` or `XS_DEBUG=1`) and
  use an app-private Unix socket only. See [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md).

Never publish tokens, account names, private IPs or unredacted logs. Report vulnerabilities
privately per [SECURITY.md](SECURITY.md).

## Build From Source

Run commands from `native-app/`:

```sh
./tests/run-host-tests.sh
./tools/fetch-deps.sh
./tools/build-deps.sh host
./tools/build-deps.sh webos
cmake -S . -B build/host -G Ninja && cmake --build build/host --target xcloud-native-host
./tools/build-webos.sh "$(cat ../VERSION)"
./tools/build-tizen.sh "$(cat ../VERSION)"
./tools/e2e-tizen.sh --all-versions --assert-only
./tools/dev-preview.sh
./tools/dev-preview.sh --watch
```

The project uses trunk-based development on `main`: feature and fix PRs target `main`,
merging app changes runs CI and publishes the rolling Preview channel, docs-only changes skip
ARMv7 builds and preview publishing, and `vX.Y.Z` tags on `main` trigger releases prepared
with `native-app/tools/prepare-release.sh <X.Y.Z>`. See
[native-app/README.md](native-app/README.md), [CONTRIBUTING.md](CONTRIBUTING.md),
[docs/SEMVER.md](docs/SEMVER.md) and [docs/HEXAGONAL.md](docs/HEXAGONAL.md).

## Contributing

Bug reports, TV testing, translations, UI polish and platform adapters are welcome. Start with
[CONTRIBUTING.md](CONTRIBUTING.md), [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) and
[SECURITY.md](SECURITY.md).

## Community

Russian-language overview and installation thread on webOS Forums:
[OpenXCloud on webOS Forums](https://webos-forums.ru/openxcloud-xbox-cloud-gaming-remote-play-t9495.html).

## Contact and Licence

Questions: [info@batuhanciftci.nl](mailto:info@batuhanciftci.nl).

OpenXCloud is an independent, non-commercial hobby and community project. It is not affiliated
with, endorsed by or sponsored by Microsoft/Xbox, LG/webOS or Samsung/Tizen. Compatibility
references are nominative only. MIT licence; forked from
[TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV). Third-party notices are in
[native-app/THIRD_PARTY_NOTICES.md](native-app/THIRD_PARTY_NOTICES.md) and
[native-app/licenses/](native-app/licenses/). Release history is in
[CHANGELOG.md](CHANGELOG.md).
