<p align="center"><img src="brand/openxcloud-app-icon-512.png" alt="OpenXCloud app icon" width="112" height="112"></p>

<h1 align="center">OpenXCloud</h1>

<p align="center"><b>Your Xbox library, at native speed. On the TV you already own.</b></p>

<p align="center">
  <img alt="MIT licence" src="https://img.shields.io/badge/licence-MIT-2ea44f.svg">
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg">
  <img alt="webOS 4.x to 11.x" src="https://img.shields.io/badge/webOS-4.x%20to%2011.x-0B1115.svg">
  <img alt="0% telemetry" src="https://img.shields.io/badge/telemetry-0%25-2ea44f.svg">
</p>

OpenXCloud is an open-source, community-built native cloud gaming and Remote Play client for LG
webOS TVs. It brings modern Xbox Cloud Gaming and console streaming to the living-room screen you
already own, including legacy webOS 4.x ARMv7 hardware that browser-based clients leave behind.

C++17 all the way down: no Chromium, no Electron, no browser runtime. Hardware video and audio
through NDL/SS4S, raw evdev controllers, adaptive bitrate, and a floating picture-in-picture window
while you browse. The same core is built to grow onto Samsung Tizen and Android TV/Android.

**Status: public pre-release 0.3.1.** Verified on LG OLED65G45LW (webOS 11.2.0); the owner reports
OpenXCloud works fluently on the legacy LG webOS 4.x TV (LG 55SM8600PLA, webOS 4.10.2), while the
formal 1.0.0 end-to-end feature matrix and real-TV verification of the new update checker and toast
remain pending. `1.0.0` is the first stable release once all exit criteria complete.

## Screenshots

Real catalog data captured on LG OLED65G45LW (webOS 11.2.0) with the OpenXCloud 0.2.1 preview
identity placeholders (`Alex Example`, `Player#1234`, `Living Room`); the cartoon avatar is
non-personal. Click any image to open the full-size 1920x1080 WebP. These 0.2.1 preview captures
do not show the 0.3.0 update checker or toast, whose real-TV verification remains pending.

| | |
|:---:|:---:|
| [![OpenXCloud Home screen with real catalog art, Jump back in cards and linked console](docs/screenshots/home.webp)](docs/screenshots/home.webp) | [![OpenXCloud Library search for HALO showing live results](docs/screenshots/library-search.webp)](docs/screenshots/library-search.webp) |
| **Home**: catalog hero, Jump back in cards and Your consoles row | **Library search**: inline search with live results |
| [![OpenXCloud Consoles tab with a linked Living Room Xbox Series S console](docs/screenshots/consoles.webp)](docs/screenshots/consoles.webp) | [![OpenXCloud Settings Audio and video panel with sliders and wrapped help](docs/screenshots/settings-video.webp)](docs/screenshots/settings-video.webp) |
| **Consoles**: linked Xbox console with Remote play | **Settings**: Audio & video controls with wrapped help |
| [![OpenXCloud Guide sidebar over Home with Last played card and Play action](docs/screenshots/guide.webp)](docs/screenshots/guide.webp) | [![OpenXCloud Profile menu with preview placeholder identity and menu actions](docs/screenshots/profile.webp)](docs/screenshots/profile.webp) |
| **Guide**: floating sidebar with Last played game and quick actions | **Profile**: menu for consoles, controllers, settings and sign out |

[See all 10 real-data screenshots and capture notes -> docs/SCREENSHOTS.md](docs/SCREENSHOTS.md).

Game titles and artwork are third-party, shown for UI demonstration only, and belong to their
owners. OpenXCloud is an independent community project, not affiliated with or endorsed by
Microsoft/Xbox, LG/webOS or game publishers. These captures were taken on webOS 11.2.0 and are
not legacy webOS 4 verification.

## Why OpenXCloud

| | |
|---|---|
| **0% telemetry** | No analytics, no tracking, no crash beacons. Nothing phones home on its own. |
| **100% private** | No OpenXCloud backend. Sign-in tokens and settings stay on the TV in app-private storage; streaming talks directly to Microsoft/Xbox services. |
| **100% native performance** | C++17 with no browser runtime: NDL/SS4S hardware H.264 decode and Opus to PCM audio, raw evdev controllers, adaptive bitrate, live HUD and logs, floating PiP. |
| **Legacy + modern** | LG webOS 4.x ARMv7 through webOS 5+ and 11.x, with automatic capability-based quality/frame rate and manual controls for both. |
| **Open source, no lock-in** | MIT licence, self-hostable Homebrew manifest, fork-friendly hexagonal core and adapters. |

## Quick start

### Homebrew Channel (recommended)

1. Install webOS Homebrew Channel on the TV (Developer Mode, or a rooted webOS 4 TV for the legacy
   path). The IPK does not require root (`rootRequired: false`).
2. Add this repository's release manifest as a custom Homebrew repo:
   `https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json`
3. Install **OpenXCloud** and launch it. Sign in with the device code shown on TV at
   `microsoft.com/link`.

### Manual IPK

1. Download `io.github.batjeciftci.openxcloud_<version>_arm.ipk` from a GitHub Release.
2. Install it with Homebrew Channel -> Install from URL, or webOS Dev Manager / `luna-send`.
3. Launch the app and complete device-code sign-in.

Release manifests are generated from the exact published IPK bytes (see
[docs/SEMVER.md](docs/SEMVER.md)). Release assets also include `full_description.html`, loaded by
Homebrew Channel through the relative `fullDescriptionUrl` in `apps.json`.

## What you get

| Area | Highlights |
|---|---|
| **Cloud gaming** | Microsoft device-code sign-in, merged Game Pass / free-to-play / owned catalog with honest cloud playability parsing, integrated Library search in a continuous five-column vertical card grid plus multi-select AND filters (Recently played / All / Game Pass / Cloud gaming / Free to play / Owned) and counts, entitlement badges, lazy cover art with a bounded disk cache and lookahead prefetch. |
| **Remote Play** | Linked Xbox consoles from your account stream directly over xHome; verified at 1080p60 on Xbox Series S. |
| **Stream tuning** | Better xCloud-inspired controls: cloud region from the account's offering regions, stream language hint, H.264 Main/Baseline preference, opt-in 1080p HQ device profile, capability-first adaptive REMB bitrate with manual cap (capable 1080p60 Auto up to 20 Mbit/s, with Wi-Fi starting at 15 and ramping when clean; legacy 720p30 keeps 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi; adapting to loss or delivery-gap stalls; explicit caps win), IPv6 candidate preference with IPv4 fallback, RTT/gap-aware NACK/RTX recovery with bounded queues, and a metadata guard against resolution drops. |
| **TV-first UI** | Xbox-style dark neutral palette with Signal Lime reserved for active/Play states, large TV-distance type scaled about 1.15x across typography, icons, spacing and panels, filled rounded pills and surfaces (no focus rings), centered Home / Consoles / Library top-bar navigation, logo-only white branding, floating Guide sidebar and Profile menu, floating Settings window with full wrapped labels/values/help (never truncated), five square art-only Jump back in cards, reference-style double-width console/featured row with distinct Series X/S/One console icons and type labels, Home-style square Library cards in a continuous vertically scrolling five-column grid with pinned inline search, keyboard overlay and multi-select AND filter chips, Performance HUD with fps, bitrate, cap, ping, delivery gap, jitter, loss and module-reported video lag, session logs, stall hint, idle warning, confirmations, and a floating PiP with click-to-resume. Paused/background sessions suppress keyframe/PLI, RTCP/REMB, adaptive, RTP recovery and audio work while keepalive continues. |
| **Controllers and remote** | Up to 4 raw evdev controllers together (DualSense, DualShock 4, Xbox, Switch, third-party) with hotplug, layout/deadzone settings, D-pad/left-stick navigation, and PlayStation prompt glyphs; all active pads' buttons/axes/triggers are sent in parallel in each 60 Hz input report over one ordered input channel. Remote Play lets controllers paired directly to the Xbox stay independent/local while the app's remote input covers up to 4 slots — up to 4 controllers from the TV in parallel; direct-to-console pads stay independent (console/game limits apply; most co-op games cap at 4). Magic Remote pointer hover and TV remote keys. Legacy webOS 4 Bluetooth pairing is built in; webOS 5+ uses the TV Bluetooth UI. |
| **Update notifications** | Settings > Account > Check for updates runs a manual comparison with the published Homebrew release and shows an up-to-date, update-available or error dialog; when a newer release exists it can open the release page in the TV browser or points you to Homebrew Channel. An opt-in Automatic update check (off by default) runs at most once per app session after Home is idle with no active streaming/PiP session, busy screen, overlay or dialog, never opens a dialog, and shows a floating in-app toast once per version. Notify only: no self-update, no token/device/telemetry data, and preview builds disable automatic checks. |
| **Localization** | English, Dutch, Turkish, French, German, Spanish, Italian, Portuguese, Polish, and Russian. Every locale is selectable in Settings, with English fallback for missing strings. |
| **Architecture** | Pure C++17 hexagonal core (`core/domain`, `core/ports`, `core/application`) with inward-only adapters and documented residual port bridges; see [docs/HEXAGONAL.md](docs/HEXAGONAL.md). |

## Supported TVs

| Platform | Status | Notes |
|---|---|---|
| LG webOS 4.x (ARMv7) | Primary target; owner reports fluent operation | 720p/30 max NDL v1 path, raw evdev input, in-app Bluetooth pairing; owner reports fluent operation on LG 55SM8600PLA (webOS 4.10.2); formal 1.0.0 exit-criteria matrix remains pending |
| LG webOS 5+ / 11.x | Verified on LG OLED65G45LW (webOS 11.2.0) | `ndl-webos5` path, up to 1080p/60, `cloudgame_active` on webOS 8.3+ |
| Samsung Tizen | Planned | Shares core domain/ports/application, Xbox protocol, WebRTC transport, and UI presenters |
| Android TV / Android | Planned | Same shared core and adapters with platform media/input layers |

## Privacy and security

OpenXCloud has no first-party server and collects no telemetry or crash reports. Account refresh
tokens and settings are stored locally in the app's `conf/` directory with restricted modes; signing
out deletes saved credentials. There are no analytics SDKs or tracking beacons in the binary.

Network facts, stated plainly:

- Sign-in, cloud catalog, streaming, and Remote Play talk to Microsoft/Xbox endpoints over HTTPS and
  WebRTC.
- Cover/hero metadata comes from the Microsoft Store display catalog, and artwork images load from
  Microsoft's image CDN.
- Remote Play WebRTC gathers NAT-traversal candidates through public STUN servers (Google and
  Cloudflare). No OpenXCloud relay or account server is involved.
- Update checks fetch only the fixed published Homebrew `apps.json` manifest from GitHub over
  HTTPS (`releases/latest/download/apps.json`) and send no account data, tokens, device IDs,
  telemetry or query secrets. Manual checking is the default and shows a status dialog; the
  opt-in Automatic update check never opens a dialog, runs at most once per app session after
  Home is idle with no active streaming/PiP session, and is disabled in preview builds. The
  checker never downloads or installs updates and never opens URLs from remote JSON; the only
  page it can open is the fixed release page built from the validated version.

Diagnostic logging is local and opt-in: create `conf/debug` or set `XS_DEBUG=1` to enable debug
logging, the local `/tmp/xcloud-native.log` file and the local-only diagnostics bridge. The bridge
listens only on an app-private mode-0600 Unix domain socket (`$HOME/conf/diagnostics.sock`), never on
TCP/LAN, and is never started in a normal release run. It exposes sanitized logs/state snapshots,
semantic UI automation over a virtual `InputSourcePort` (exclusive TTL lease, 120 ms action rate
limit, panic/resume), and redacted SDL UI or optional webOS composite screenshots to a host CLI
over an SSH Unix-socket tunnel; tokens, device codes, emails, gamertags, IPs, MACs, serials and
query secrets are redacted before leaving the process. There is no telemetry, external connection
or OpenXCloud backend. Details, security boundaries and worker scenarios:
[docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md). Debug logs can include console/game names and Bluetooth
device details, so review them before sharing. On-screen session logs stay on the TV. Never paste
tokens, account names, private IPs, or unredacted logs into public issues; report vulnerabilities
privately per [SECURITY.md](SECURITY.md).

## Build and develop

Run commands from `native-app/`:

```sh
./tests/run-host-tests.sh                    # host tests + core boundary check
./tools/fetch-deps.sh                        # fetch pinned third-party sources
./tools/build-deps.sh host                   # desktop libdatachannel
./tools/build-deps.sh webos                  # TV libdatachannel + static libopus
cmake -S . -B build/host -G Ninja && cmake --build build/host --target xcloud-native-host
./tools/build-webos.sh "$(cat ../VERSION)"   # cross-build IPK + Homebrew manifest
```

Release icons and `appinfo.json` in `native-app/webos/app/` stay untouched. Local preview
builds install side by side with the release app as `io.github.batjeciftci.openxcloud.preview`
(title `OpenXCloud Preview`), with the diagonal PREVIEW icons, the same numeric webOS version
(for example `0.1.11`), and a local IPK named
`io.github.batjeciftci.openxcloud.preview_<version>_arm.ipk`. Preview builds skip Homebrew
manifests and keep their own tokens/settings under the preview app's `conf/` directory: sign in
separately on the preview app or deliberately seed local test credentials, never print
secrets, and leave release data untouched. Preview builds disable the opt-in automatic update
network check; the manual Check for updates action still reads only the release package id.
Preview IPKs are local-only and never published to
Homebrew; release app id, IPK filename, paths and Homebrew manifests are unchanged.
Authoritative/reference screenshots use live TV data with real catalog/library/console/game
content and PII removed or masked; host fixture renders are development smoke only. See
[native-app/README.md](native-app/README.md), [docs/SEMVER.md](docs/SEMVER.md) and the
screenshot policy in [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md#screenshots-and-preview-policy).

Developer reference, protocol notes, and build details live in
[native-app/README.md](native-app/README.md). Architecture boundaries are documented in
[docs/HEXAGONAL.md](docs/HEXAGONAL.md), and the opt-in local diagnostics/preview bridge is in
[docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md).

## Contributing

OpenXCloud is an open-source project and library for the community, and everyone is welcome to help.
Whether you own a legacy webOS 4 TV, a modern LG TV, a controller you want supported, or a target
platform you want to bring up, contributions are welcome: bug reports, TV testing, translations,
documentation, UI polish, protocol work, and new platform adapters.

- Start with [CONTRIBUTING.md](CONTRIBUTING.md) and [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
- Security reports: [SECURITY.md](SECURITY.md).
- Planned platform work shares the core and welcomes Samsung Tizen, Android TV/Android, and other
  contributors who want to help revive older TVs.

## Contact

General project questions and maintainer contact: [info@batuhanciftci.nl](mailto:info@batuhanciftci.nl).
Do not report security vulnerabilities in public issues or discussions; use the private channels in
[SECURITY.md](SECURITY.md).

## Disclaimer and licence

OpenXCloud is an independent, non-commercial hobby and community project. It is not affiliated with,
endorsed by, or sponsored by Microsoft/Xbox, LG/webOS, or Samsung/Tizen. Xbox, xCloud, webOS, and
Tizen are trademarks of their respective owners. Compatibility references are nominative only.

MIT licence, forked from [TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV). Third-party
licences and notices are in [native-app/THIRD_PARTY_NOTICES.md](native-app/THIRD_PARTY_NOTICES.md)
and [native-app/licenses/](native-app/licenses/), and are bundled in every IPK. See
[CHANGELOG.md](CHANGELOG.md) for release history.
