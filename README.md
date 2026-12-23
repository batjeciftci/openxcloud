<p align="center"><img src="brand/openxcloud-app-icon-512.png" alt="OpenXCloud app icon" width="128" height="128"></p>

<h1 align="center">OpenXCloud</h1>

<p align="center"><b>Xbox Cloud Gaming and Remote Play, natively on LG webOS.</b></p>

<p align="center">
  <a href="LICENSE"><img alt="MIT licence" src="https://img.shields.io/badge/licence-MIT-2ea44f.svg"></a>
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg">
  <img alt="webOS 3.5 to 11.x" src="https://img.shields.io/badge/webOS-3.5%20to%2011.x-0B1115.svg">
  <img alt="No Chromium" src="https://img.shields.io/badge/Chromium-none-2ea44f.svg">
  <img alt="0% telemetry" src="https://img.shields.io/badge/telemetry-0%25-2ea44f.svg">
</p>

OpenXCloud is a native C++17 cloud gaming and Remote Play client for LG webOS TVs, built for
webOS 3.5 ARMv7 through webOS 11.x. It renders through SDL2 and uses hardware video decoding,
Opus audio and raw controller input, with no Chromium, Electron or browser runtime.

> **Status:** 0.4.0 public preview. Verified on LG OLED65G45LW (webOS 11.2.0). Legacy webOS
> 3.9.3 is container-verified in Beanjar (ndl-webos4, 720p30 target, diagnostics and live cloud
> stream); real-TV verification for webOS 3.5-4.10.2 and the remaining 1.0.0 exit criteria are
> still pending.

## Screenshots

| Home | Library |
|:---:|:---:|
| [![OpenXCloud Home with catalog hero, Jump back in cards and console row](docs/screenshots/home.webp)](docs/screenshots/home.webp) | [![OpenXCloud Library with search results and cover grid](docs/screenshots/library-search.webp)](docs/screenshots/library-search.webp) |
| **Home**: catalog hero, Jump back in row and linked consoles | **Library**: inline search, filters and cover grid |
| [![OpenXCloud Consoles screen with linked console](docs/screenshots/consoles.webp)](docs/screenshots/consoles.webp) | [![OpenXCloud Settings screen with video controls](docs/screenshots/settings-video.webp)](docs/screenshots/settings-video.webp) |
| **Consoles**: Remote Play cards and console status | **Settings**: video, audio and streaming controls |

Captured on LG OLED65G45LW (webOS 11.2.0) with real catalog data and preview placeholders.
[More screenshots](docs/SCREENSHOTS.md).

### GTA VI Remote Play

| | |
|:---:|:---:|
| [![OpenXCloud Home with Grand Theft Auto VI artwork, Jump back in cards and Living Room console](docs/screenshots/gta6-home.webp)](docs/screenshots/gta6-home.webp) | [![OpenXCloud Consoles screen with linked Living Room Xbox Series S console](docs/screenshots/gta6-consoles.webp)](docs/screenshots/gta6-consoles.webp) |
| **Home**: Grand Theft Auto VI artwork, Jump back in cards and linked Living Room console | **Consoles**: Living Room Xbox Series S with Remote play |
| [![OpenXCloud Home with Grand Theft Auto VI playing live in the floating PiP window](docs/screenshots/gta6-pip-home.webp)](docs/screenshots/gta6-pip-home.webp) | [![Live GTA VI Remote Play gameplay at the twilight gas station](docs/screenshots/gta6-remote-play-01.webp)](docs/screenshots/gta6-remote-play-01.webp) |
| **PiP**: Home browsing while Grand Theft Auto VI plays live in the floating PiP window | **Remote Play**: twilight gas-station opening |
| [![Live GTA VI Remote Play cinematic close-up at the gas station](docs/screenshots/gta6-remote-play-02.webp)](docs/screenshots/gta6-remote-play-02.webp) | [![Live GTA VI Remote Play gameplay walking past the gas pumps](docs/screenshots/gta6-remote-play-03.webp)](docs/screenshots/gta6-remote-play-03.webp) |
| **Remote Play**: cinematic close-up at the gas station | **Remote Play**: walking past the pumps |

Captured on the Beanjar LG webOS 4.10.2 TV VM (55SM9000PUA) from a local clean
release-branded OpenXCloud 0.4.3 capture build with live catalog and Remote Play data, preview
placeholder identity (`Alex Example`, `Player#1234`, `Living Room`) and a non-personal
cartoon burger avatar. All six captures were audited for PII and show no preview watermark,
ribbon, tokens, account data, private IPs, device addresses or session IDs. Grand Theft
Auto VI and its artwork and footage belong to their owners: these images are UI demonstration
and reference only, not OpenXCloud branding, store art or paid marketing without permission.
OpenXCloud is an independent, non-commercial project.
[Capture provenance and all screenshots](docs/SCREENSHOTS.md#gta-vi-remote-play-gallery).

## Why OpenXCloud

- **Built for the TV you own.** Runs natively on old webOS 3.5/4 ARMv7 hardware and modern
  webOS 11 TVs, without throwing away older displays.
- **Native by design.** C++17, NDL/SS4S hardware H.264 decode, Opus audio and libdatachannel
  WebRTC. No Chromium, no Electron, no browser runtime.
- **Cloud and console gaming.** Xbox Cloud Gaming and Remote Play over xHome, with linked
  consoles, resolution and frame-rate controls, conservative adaptive bitrate and a performance
  HUD.
- **A real TV interface.** Home, Library, Consoles, Guide, Profile, Settings, floating PiP,
  remote and controller navigation, and ten languages.
- **Library tools that keep up.** Merged catalog, instant search, multi-select filters,
  playability badges, cached cover art and lookahead prefetch.
- **Controller-ready.** Up to four raw evdev controllers, DualSense/DS4/Xbox/Switch/third-party
  layouts, TV remote and Magic Remote input, and in-app Bluetooth2 pairing on webOS 4 (webOS
  3.x uses the system Bluetooth menu). Stick axes default to the official web client's raw
  values (Controller deadzone Off); an optional 4/8/15% radial deadzone remains configurable.
- **Private and local.** No OpenXCloud backend, no telemetry, no analytics. Tokens and settings
  stay in the app's private storage.

## Install

An Xbox/Microsoft account with access to Xbox Cloud Gaming and/or Remote Play is required.
Sign-in uses the device code shown on the TV at `microsoft.com/link`.

### Homebrew Channel (recommended)

| Channel | Installs | Custom Homebrew repo URL |
|---|---|---|
| Stable (`main`, `v*` releases) | OpenXCloud | `https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json` |
| Preview (`preview` branch) | OpenXCloud Preview | `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json` |

1. Install webOS Homebrew Channel on the TV (Developer Mode, or a rooted legacy webOS TV).
   The IPK does not require root.
2. Add the Stable URL, the Preview URL, or both as custom Homebrew repositories.
3. Install **OpenXCloud** for stable releases or **OpenXCloud Preview** for test builds, then
   launch the app.

Both channels can be installed side by side. `OpenXCloud Preview` uses its own app id, ribbon
assets, watermark and isolated settings/data. It updates when the `preview` branch publishes
and never changes release version files or manifests. Use only the URLs above; the tracked
`homebrew/apps.json` files are release build inputs, not a live preview manifest. See
[docs/SEMVER.md](docs/SEMVER.md).

### Manual IPK

Download `io.github.batjeciftci.openxcloud_<version>_arm.ipk` from a GitHub Release and install
it through Homebrew Channel, webOS Dev Manager or `luna-send`.

## Supported TVs

| Platform | Status | Notes |
|---|---|---|
| LG webOS 3.5-4.x (ARMv7) | Legacy target (720p30, NDL v1) | Container-verified on webOS 3.9.3 (`ndl-webos4` video/audio and live cloud stream in Beanjar); real-TV verification pending, webOS 3.5 hardware untested. In-app Bluetooth2 pairing on webOS 4.x only; 2017 `m16p` SoC direct NDL audio is disabled by SS4S (use `m16plite` or later) |
| LG webOS 5+ / 11.x | Verified on LG OLED65G45LW (webOS 11.2.0) | `ndl-webos5`, up to 1080p60, cloud game active hint on webOS 8.3+ |
| Samsung Tizen | Planned | Shared core; platform media/input adapters needed |
| Android TV / Android | Planned | Shared core; platform media/input adapters needed |

## Privacy and network

OpenXCloud has no backend, analytics, telemetry or crash reporting. Signing out deletes saved
credentials from the app's private `conf/` directory.

- Authentication, catalog, artwork, cloud streams and Remote Play connect to Microsoft/Xbox
  endpoints.
- Remote Play WebRTC uses public STUN servers (Google and Cloudflare).
- Update checks read the fixed manifest for the installed channel (release or preview) from
  GitHub and send no account data or device identifiers. Both channels check automatically once
  per session after Home is idle and update through Homebrew Channel.
- Debug logging and the local diagnostics bridge are opt-in (`conf/debug` or `XS_DEBUG=1`) and
  use an app-private Unix socket only. See [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md).

Never publish tokens, account names, private IPs or unredacted logs. Report vulnerabilities
privately per [SECURITY.md](SECURITY.md).

## Build from source

Run commands from `native-app/`:

```sh
./tests/run-host-tests.sh
./tools/fetch-deps.sh
./tools/build-deps.sh host
./tools/build-deps.sh webos
cmake -S . -B build/host -G Ninja && cmake --build build/host --target xcloud-native-host
./tools/build-webos.sh "$(cat ../VERSION)"
./tools/dev-preview.sh
./tools/dev-preview.sh --watch
```

The project uses Git Flow-lite: feature and fix PRs target `preview`, tested changes promote
to `main`, and `vX.Y.Z` tags on `main` trigger releases. See
[native-app/README.md](native-app/README.md), [CONTRIBUTING.md](CONTRIBUTING.md),
[docs/SEMVER.md](docs/SEMVER.md) and [docs/HEXAGONAL.md](docs/HEXAGONAL.md).

## Contributing

Bug reports, TV testing, translations, UI polish and platform adapters are welcome. Start with
[CONTRIBUTING.md](CONTRIBUTING.md), [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) and
[SECURITY.md](SECURITY.md).

## Community

Russian-language overview and installation thread on webOS Forums:
[OpenXCloud on webOS Forums](https://webos-forums.ru/openxcloud-xbox-cloud-gaming-remote-play-t9495.html).

## Contact and licence

Questions: [info@batuhanciftci.nl](mailto:info@batuhanciftci.nl).

OpenXCloud is an independent, non-commercial hobby and community project. It is not affiliated
with, endorsed by or sponsored by Microsoft/Xbox, LG/webOS or Samsung/Tizen. Compatibility
references are nominative only. MIT licence; forked from
[TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV). Third-party notices are in
[native-app/THIRD_PARTY_NOTICES.md](native-app/THIRD_PARTY_NOTICES.md) and
[native-app/licenses/](native-app/licenses/). Release history is in
[CHANGELOG.md](CHANGELOG.md).
