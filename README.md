<p align="center"><img src="brand/openxcloud-app-icon-512.png" alt="OpenXCloud app icon" width="128" height="128"></p>

<h1 align="center">OpenXCloud</h1>

<p align="center"><b>Native Xbox Cloud Gaming and Remote Play on smart TVs. One pure C++17 engine, zero browser UI.</b></p>

<p align="center">
  <a href="LICENSE"><img alt="MIT licence" src="https://img.shields.io/badge/licence-MIT-2ea44f.svg"></a>
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg">
  <img alt="webOS 3.5 to 11.x" src="https://img.shields.io/badge/webOS-3.5%20to%2011.x-0B1115.svg">
  <img alt="Tizen 5.5+" src="https://img.shields.io/badge/Tizen-5.5%2B-0B1115.svg">
  <img alt="Android 5.0+ / Android TV" src="https://img.shields.io/badge/Android%20TV-API%2021%2B-0B1115.svg">
  <img alt="0% telemetry" src="https://img.shields.io/badge/telemetry-0%25-2ea44f.svg">
  <img alt="webOS IPK ~4.7 MB" src="https://img.shields.io/badge/webOS%20IPK-~4.7%20MB-0B1115.svg">
  <img alt="Tizen WGT ~2.7 MB" src="https://img.shields.io/badge/Tizen%20WGT-~2.7%20MB-0B1115.svg">
  <img alt="Android APK ~33 MB" src="https://img.shields.io/badge/Android%20APK-~33%20MB-0B1115.svg">
</p>

<p align="center">
  <a href="#screenshots">Screenshots</a> |
  <a href="#lg-webos-35-to-11x">Install (LG webOS)</a> |
  <a href="#samsung-tizen-55-2020-tvs">Install (Samsung Tizen)</a> |
  <a href="#android-tv-google-tv-and-android-50">Install (Android TV)</a> |
  <a href="#why-openxcloud">Why OpenXCloud</a> |
  <a href="#compatibility">Compatibility</a> |
  <a href="#build-from-source">Build from source</a>
</p>

Most TV streaming clients ship a browser engine to a television with a 1 GHz ARMv7 core and
call it an app. OpenXCloud skips the browser stack and runs one pure C++17 native engine as
close to bare metal as each TV OS allows. On **LG webOS**, it ships as an ARMv7 ELF binary
(**~4.7 MB** IPK, `< 5 MB`, zero Chromium) using SDL2, `libdatachannel` WebRTC, Opus audio, raw Linux
evdev controllers, and NDL/SS4S hardware H.264 decode. On **Samsung Tizen 5.5+**, the same
C++17 core, UI, and WebRTC stack compiles to a **~2.7 MB** signed WebAssembly `.wgt` using
Samsung's EMSS `kLowLatency` hardware decode and Tizen Sockets, with zero React or DOM web
UI. On **Android TV, Google TV, Fire TV, Nvidia Shield, Sony Bravia, and Android 5.0+**, the
same C++17 engine compiles natively (`armeabi-v7a`, `arm64-v8a`, `x86_64`) into a **~33 MB**
universal signed `.apk` with Android NDK `AMediaCodec` hardware H.264 decode, SDL2 GLES2 UI +
AAudio/OpenSL ES audio, and a bundled Mozilla CA store for 2015+ Android 5-7 TVs. All targets
support Xbox Cloud Gaming and Remote Play with 0% telemetry.

> **Status:** Public preview. Verified on real hardware with **LG OLED65G45LW (webOS
> 11.2.0)**. Legacy **webOS 3.9.3** is container-verified in Beanjar (`ndl-webos4`, 720p30
> target, diagnostics, and live cloud stream). **Samsung Tizen 5.5 and 6.5** are
> container-built as signed `.wgt` packages and verified with headless Chromium WASM E2E.
> **Android TV / Android (`minSdk 21`)** is now live in `v1.1.0` as a universal signed `.apk`
> (`armeabi-v7a`, `arm64-v8a`, `x86_64`) and verified on a KVM-accelerated Android TV API 36
> emulator including live Cloud Gaming stream, live PiP, and Home -> Background -> Resume
> recovery. Real-TV hardware verification for webOS 3.5-4.10.2, physical Samsung Tizen TVs
> (beyond early community install/sign-in tests), and physical Android TV / Sony Bravia
> hardware remains pending.

## Screenshots

| Home | Library |
|:---:|:---:|
| [![OpenXCloud Home with catalog hero, Jump back in cards and console row](docs/screenshots/home.webp)](docs/screenshots/home.webp) | [![OpenXCloud Library with search results and cover grid](docs/screenshots/library-search.webp)](docs/screenshots/library-search.webp) |
| **Home**: catalog hero, Jump back in row and linked consoles | **Library**: inline search, filters and cover grid |
| [![OpenXCloud Consoles screen with linked console](docs/screenshots/consoles.webp)](docs/screenshots/consoles.webp) | [![OpenXCloud Settings screen with video controls](docs/screenshots/settings-video.webp)](docs/screenshots/settings-video.webp) |
| **Consoles**: Remote Play cards and console status | **Settings**: video, audio and streaming controls |

Captured on LG OLED65G45LW (webOS 11.2.0) with real catalog data and preview placeholders.
[More screenshots](docs/SCREENSHOTS.md).

### GTA VI Remote Play showcase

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

## Install

> **Prerequisite:** An Xbox/Microsoft account with access to Xbox Cloud Gaming and/or Remote
> Play is required. Sign-in uses the device code displayed on the TV at `microsoft.com/link`.

### Choose your TV

| TV platform | Package format | Recommended install | Root required |
|---|---|---|---|
| [LG webOS (3.5 to 11.x)](#lg-webos-35-to-11x) | `.ipk` (~4.7 MB ARMv7 ELF) | webOS Homebrew Channel | No |
| [Samsung Tizen (5.5+, 2020+ TVs)](#samsung-tizen-55-2020-tvs) | `.wgt` (~2.7 MB signed WASM) | `ci/scripts/containers.sh tizen-install` or `sdb` / Tizen Studio CLI | No |
| [Android TV / Google TV / Android (5.0+)](#android-tv-google-tv-and-android-50) | `.apk` (~33 MB universal 3-ABI native) | `adb install` or sideload on TV / phone | No |
| [Linux Desktop & Steam Deck (x86_64)](#linux-desktop-and-steam-deck-x86_64) | `.AppImage` / portable `.tar.gz` | Run `.AppImage` or add as Non-Steam Game | No |

### LG webOS (3.5 to 11.x)

The recommended way to install and keep OpenXCloud updated on LG webOS is **webOS Homebrew
Channel**.

| Channel | App title | Custom Homebrew repository URL |
|---|---|---|
| **Stable** (`v*` releases) | OpenXCloud | `https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json` |
| **Preview** (`main` app changes) | OpenXCloud Preview | `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json` |

1. Install **webOS Homebrew Channel** on the TV (via Developer Mode or a rooted legacy webOS
   TV). OpenXCloud itself does not require root.
2. Open Homebrew Channel settings and add the **Stable** URL, the **Preview** URL, or both as
   custom repositories.
3. Install **OpenXCloud** (stable releases) or **OpenXCloud Preview** (rolling builds), then
   launch it from the TV home bar.

Both channels install **side by side**. `OpenXCloud Preview` uses its own app ID
(`io.github.batjeciftci.openxcloud.preview`), diagonal preview ribbon, on-screen watermark,
and isolated `conf/` storage, so testing a Preview build never touches Stable tokens or
settings. Both repository URLs stay fixed; the tracked `homebrew/apps.json` file is a
release build input, not a live preview manifest. See [docs/SEMVER.md](docs/SEMVER.md).

<details>
<summary>Manual .ipk install (Dev Manager, ares-install, or luna-send)</summary>

Download `io.github.batjeciftci.openxcloud_<version>_arm.ipk` from
[GitHub Releases](https://github.com/batjeciftci/openxcloud/releases) (or build it under
`dist/`), then use any of the options below:

- **webOS Dev Manager:** Open the **Apps** tab, click **Install**, and select the downloaded
  `.ipk`.
- **webOS CLI (`ares-install`):**
  ```sh
  ares-install -d <tv-device-name> io.github.batjeciftci.openxcloud_<version>_arm.ipk
  ```
- **Repository SSH helper (`luna-send`):** From the repo root, streams the package over SSH
  and installs through `com.webos.appInstallService/dev/install`:
  ```sh
  TV_HOST=<tv-ssh-alias-or-ip> release/scripts/tv-install.sh dist/io.github.batjeciftci.openxcloud_<version>_arm.ipk
  ```
- **Direct `luna-send` on the TV:** Copy the `.ipk` to `/tmp/` on the TV and run:
  ```sh
  luna-send -i -f luna://com.webos.appInstallService/dev/install \
    '{"id":"io.github.batjeciftci.openxcloud","ipkUrl":"/tmp/io.github.batjeciftci.openxcloud_<version>_arm.ipk","subscribe":true}'
  ```

For a Preview build, substitute `io.github.batjeciftci.openxcloud.preview` as the `id` and
filename prefix.

</details>

### Samsung Tizen (5.5+, 2020+ TVs)

> **Note:** Tizen 3.0-5.0 TVs are **not supported** because they lack WASM Player and Tizen
> Sockets. Physical Samsung TV hardware validation is still pending; current verification
> covers containerized `.wgt` builds and headless Chromium WASM E2E for Tizen 5.5 and 6.5.

1. **Enable Developer Mode on the TV:** Open **Apps**, press `12345` on the remote, turn
   **Developer Mode** on, enter your PC's IP address as the **Host PC IP**, and reboot the TV.
2. **Get the signed widget:** Download `OpenXCloud_<version>_tizen.wgt` from
   [GitHub Releases](https://github.com/batjeciftci/openxcloud/releases) into `dist/`, or
   build it locally with `release/scripts/build-tizen.sh "$(cat VERSION)"`.
3. **Install over the network** using the repository container helper from the repo root
   (no local Tizen Studio installation required; requires Podman):
   ```sh
   ci/scripts/containers.sh tizen-install <TV_IP> dist/OpenXCloud_<version>_tizen.wgt
   ```
4. **Launch OpenXCloud** from the TV's Apps screen.

<details>
<summary>Direct install with sdb / Tizen Studio CLI</summary>

If you already have Tizen Studio CLI (`sdb` and `tizen`) installed on your machine:

```sh
sdb connect <TV_IP>:26101
tizen install -n OpenXCloud_<version>_tizen.wgt -s <TV_IP>:26101 -- <dir-containing-wgt>
```

- `<TV_IP>` is your Samsung TV's LAN IP address (`26101` is the default `sdb` port).
- `<dir-containing-wgt>` is the **directory** that holds `OpenXCloud_<version>_tizen.wgt`
  (for example `dist`), not the full path to the `.wgt` file.
- If you prefer a named device from `sdb devices`, pass `-t <target-name>` instead of
  `-s <TV_IP>:26101`.

</details>

<details>
<summary>Tizen 8 / 9 certificate error (install failed[118, -12]) &amp; no-PC Android Termux install</summary>

Community workflow shared by `u/Ch1zko` (tested on Samsung `UN43DU8000GXZS`, Tizen 9.0):

- Newer Tizen 8 and 9 TVs can reject the pre-signed `.wgt` with `install failed[118, -12]`
  (`Invalid certificate chain with certificate in signature`) because Samsung requires a
  certificate bound to the TV's 13-character DUID.
- Without a PC, you can re-sign and install from an Android phone using Termux and
  `Apps2Samsung.Cli`:
  1. Enable Developer Mode on the TV and set **Host PC IP** to your Android phone's LAN IP.
  2. In Termux, install the .NET runtime (`pkg install dotnet-runtime-10.0`) and download
     `Apps2Samsung.Cli` plus `OpenXCloud_<version>_tizen.wgt`.
  3. Run:
     ```sh
     ./apps2samsung-cli install OpenXCloud_<version>_tizen.wgt --tv <TV_IP>
     ```
     The tool reads the TV's DUID, opens Samsung account sign-in in the browser, generates a
     matching Public certificate, re-signs the `.wgt`, and installs it.

</details>

#### Optional: bring your own Samsung TV client certificate

Samsung mTLS is **not** required for `1080p HQ` or `1440p` streaming (up to 30 Mbit/s): both
use standard regional GSSV endpoints over regular server-only TLS.

On Samsung TVs, a sideloaded public-certificate `.wgt` (`OpenXCloud.OpenXCloud`) does **not**
inherit Samsung Gaming Hub's partner client certificate or `SAMSUNGTV` entitlement for
device-restricted titles (`400 DeviceTypeNotAllowed`, such as *Grand Theft Auto VI*). In
addition, Tizen WASM's `/conf` directory lives in browser IndexedDB (`IDBFS`) rather than a
host filesystem folder reachable over `sdb`, so BYO `conf/samsung_mtls.*` files apply only to
filesystem-backed targets (**LG webOS**, **Android**, and the **desktop host**), not
`sdb`-copied Tizen `/conf`.

If you already own a compatible Samsung certificate chain for your TV, place these two files
in the app's private `conf/` directory (the same directory used for `tokens.json`) on webOS or
Android, or in `~/.config/xcloud-native/` (or the directory containing `$XS_TOKENS`) on the
desktop host (`xcloud-native-host`):

- `samsung_mtls.pem`: full 4-certificate PEM chain.
- `samsung_mtls.key`: matching unencrypted PEM private key (encrypted keys using
  `BEGIN ENCRYPTED PRIVATE KEY` or `Proc-Type: 4,ENCRYPTED` are rejected as invalid).

The app never bundles, generates, downloads, or logs certificate or key contents, common
names, serial numbers, or DUIDs; it only checks that both files are regular, non-empty files
up to 256 KiB with unencrypted PEM markers. Only use your own device's certificate: these
certificates are bound to a TV, and sharing or copying another TV's chain can break or revoke
access. If the files are absent, incomplete, invalid, or rejected by Samsung, Samsung BYO mTLS
stays off and requests fall back automatically to the clean flow (and cached `tokens.json`
entries are reconciled automatically when files are added or removed). Real-TV handshakes with
a physical Samsung certificate are not hardware-verified yet.

### Android TV, Google TV and Android (5.0+)

> **Note:** Supports Android 5.0 Lollipop (`minSdk 21`) through Android 16 (`targetSdk 36`)
> across `armeabi-v7a`, `arm64-v8a`, and `x86_64`, including **Sony Bravia, TCL, Philips,
> Hisense, Xiaomi, Nvidia Shield TV, Chromecast with Google TV, Onn, Fire TV (Fire OS 5+),
> and generic Android 5.0+ TVs, streaming boxes, tablets, and phones**. Live in `v1.1.0` and
> verified on a KVM Android TV API 36 emulator (live Cloud Gaming stream, live PiP, and
> Home -> Background -> Resume recovery); physical Android TV / Sony Bravia hardware
> validation is pending.

1. Download `OpenXCloud_<version>_android.apk` (~33 MB universal 3-ABI build) from
   [GitHub Releases](https://github.com/batjeciftci/openxcloud/releases) (or build locally
   with `release/scripts/build-android.sh "$(cat VERSION)"`).
2. Install using either method below:
   - **Sideload directly on TV or phone (no PC required):** Download the `.apk` using
     **Downloader** (short code **7092639**, redirecting via `aftv.news/7092639` to
     [GitHub Releases](https://github.com/batjeciftci/openxcloud/releases/latest)), copy it
     over a **USB drive**, or open it with a TV file manager (with **Install unknown apps**
     enabled for that app).
   - **Install over `adb`** (with Developer Options / USB or Network Debugging enabled):
     ```sh
     adb connect <TV_IP>:5555
     adb install -r OpenXCloud_<version>_android.apk
     ```
3. Launch **OpenXCloud** from the Android TV Apps row (Leanback banner) or Android launcher.

Official releases are signed with a persistent release certificate, so future updates install
cleanly in place without uninstalling.

### Linux Desktop and Steam Deck (x86_64)

> **Note:** Native C++17 Linux client with FFmpeg hardware H.264 decode (`VAAPI` for AMD/Steam
> Deck/Intel, `VDPAU` for older NVIDIA/AMD GPUs, `CUDA` for NVIDIA, automatic CPU fallback) and
> baseline `x86-64` builds for broad legacy PC compatibility. Starts in a 1280x720 resizable HiDPI window on desktop, starts borderless fullscreen
> automatically in Steam Gaming Mode (`SteamDeck=1`, `SteamGamepadUI=1`, or
> `GAMESCOPE_WAYLAND_DISPLAY`), and toggles borderless fullscreen on any screen with `F11` or
> `Alt+Enter` (`F1` / `Tab` opens the in-stream menu). Physical Steam Deck hardware and live Xbox
> streaming verification remain pending.

1. Download `OpenXCloud_<version>_linux_x86_64.AppImage` or
   `OpenXCloud_<version>_linux_x86_64.tar.gz` from
   [GitHub Releases](https://github.com/batjeciftci/openxcloud/releases) (or build locally with
   `release/scripts/build-desktop-linux.sh "$(cat VERSION)"`).
2. Run directly:
   ```sh
   chmod +x OpenXCloud_<version>_linux_x86_64.AppImage
   ./OpenXCloud_<version>_linux_x86_64.AppImage
   ```
   Or extract the portable `.tar.gz` and run `./AppRun`. Pass `--fullscreen` or `--windowed` to
   override startup mode. On Steam Deck, add the `.AppImage` as a Non-Steam Game in Desktop Mode
   to launch directly into borderless fullscreen from Gaming Mode.

## Why OpenXCloud

### Built like a console app, not a web page

One shared C++17 core (`packages/core/`) and platform-neutral TV shell (`packages/shell/`)
drive all three TV platforms behind strict adapter boundaries (see
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/HEXAGONAL.md](docs/HEXAGONAL.md)).

| Layer | LG webOS (3.5 to 11.x) | Samsung Tizen (5.5+) | Android & Android TV (5.0+) |
|---|---|---|---|
| **Runtime** | Native ARMv7 ELF binary (`-O2`, zero Chromium) | C++17 WebAssembly via Samsung Emscripten 1.39.4.7 | Native 3-ABI ELF (`armeabi-v7a`, `arm64-v8a`, `x86_64`, zero WebView/Chromium) |
| **UI** | SDL2 native shell (10 languages, floating PiP) | Same SDL2 C++17 shell on WebGL canvas (zero React/DOM web UI) | Same SDL2 GLES2 C++17 shell + sticky immersive & floating PiP |
| **Video decode** | Hardware H.264 via NDL/SS4S (`ndl-webos4` 720p30; `ndl-webos5` up to 1080p60) | Hardware H.264 via EMSS (`Mode::kLowLatency`) | Hardware H.264 via NDK `AMediaCodec` (staged fallback for legacy & modern decoders) |
| **Audio** | Opus decoded off-thread to PCM, NDL/SS4S output | Opus decoded to PCM S16 stereo, EMSS `audio/webm; codecs="pcm"` | Opus decoded off-thread to PCM, SDL2 AAudio / OpenSL ES output |
| **Transport** | `libdatachannel` WebRTC (Cloud Gaming and Remote Play) | `libdatachannel` WebRTC over Tizen Sockets (`ENVIRONMENT_MAY_BE_TIZEN=1`) | `libdatachannel` WebRTC + bundled Mozilla CA store (2015+ Android 5-7 TLS support) |
| **Input** | Raw Linux evdev pads (`/dev/input/eventN`), TV and Magic Remote | HTML5/Emscripten Gamepad API, optional Tizen TV remote keys, Game Mode metadata on 6.5+ | SDL2 GameController (Bluetooth & USB gamepads), Android TV remote D-pad & Back |
| **Storage** | App-private `conf/` directory (`0600` atomic writes) | Emscripten IDBFS mounted at `/conf` (IndexedDB) | App-private `files/conf/` directory |
| **Package size** | ~4.7 MB `.ipk` (under the 5 MB target) | ~2.7 MB signed `.wgt` | ~33 MB universal 3-ABI signed `.apk` (16 KB page-aligned) |
| **Telemetry** | 0% | 0% | 0% |

### Engineering highlights

- **No browser tax.** Pure C++17 (`-Wall -Wextra` clean), SDL2, `libdatachannel` WebRTC, Opus
  audio, and direct hardware H.264 decode. Zero Chromium, Electron, or React web UI.
- **Instant Home from a bounded snapshot.** A versioned, atomic local snapshot
  (`conf/cache/startup.json` plus a separate avatar file) publishes the profile, catalog, and
  linked consoles before any network call returns, then refreshes in the background with a
  non-intrusive `Refreshing Home...` state. Rejected sign-in clears it; transient network
  errors keep cached Home usable.
- **Media work stays off the receive thread.** The DTLS/SCTP receive callback only enqueues
  raw RTP/RTCP. Dedicated video RTP, audio media, and video media workers handle recovery,
  depacketization, inspection, and sink feeding behind bounded queues (**8 video frames /
  4 MiB**, **32 audio packets / 256 KiB**) and fixed sequence-indexed RTP recovery rings, so
  a slow NACK, Opus decode, or hardware feed cannot stall incoming packets, acknowledgements,
  or controller input.
- **ARMv7 builds at `-O2`.** The webOS binary and its ARMv7 third-party libraries
  (`libopus`, `libdatachannel`) compile at `-O2` instead of `-O1`/`MinSizeRel` (avoiding the
  GCC 12 `-O3` hang in `libdatachannel`), keeping legacy hardware responsive.
- **Official raw controller stick math.** Stick normalization follows Chromium joydev
  center/flat slope math with kernel `flat` read via `EVIOCGABS`. Deadzone defaults to Off
  (raw axes, optional 4/8/15% radial deadzone in Settings), analog reports coalesce while
  discrete button edges stay ordered, and unacknowledged reports retry with a bounded count.
- **Resilient startup and error recovery.** Accounts outside supported Xbox Cloud Gaming
  regions start in Remote Play-only mode instead of failing profile load; the optional
  Settings -> Streaming **Bypass region lock** setting (`Off`, `Brazil`, `Japan`, `Korea`,
  `Poland`, `United States`) can spoof the Xbox Cloud Gaming login location with a supported
  country IP to unlock cloud gaming, use at your own risk like a VPN. In already-supported
  regions Xbox may ignore the spoofed IP for server-region selection. Failed sign-in never
  persists a broken token file, startup errors explain the actual account or connection
  problem, and the error screen offers **Sign out** to recover a saved session.
- **Floating PiP while you browse.** Keep a live stream running in the PiP window while
  moving through Home, Library, or Consoles without tearing down the session.
- **10 languages, full TV navigation.** Home, Library, Consoles, Guide, Profile, and Settings
  are navigable by TV remote, Magic Remote, or controller in English, Dutch, Turkish, French,
  German, Spanish, Italian, Portuguese, Polish, and Russian.
- **Merged catalog.** Combines Game Pass and owned/free offerings with instant inline search,
  multi-select filters, playability badges, cached cover art, and lookahead prefetch.
- **Side-by-side channels.** Stable (`OpenXCloud`) and Preview (`OpenXCloud Preview`) use
  separate app IDs and isolated `conf/` storage so test builds never touch release state.

## Compatibility

| Platform | Status | Notes |
|---|---|---|
| **LG webOS 5+ / 11.x** | Real-TV verified | Verified on **LG OLED65G45LW (webOS 11.2.0)**; `ndl-webos5`, up to 1080p60, `cloudgame_active` hint on webOS 8.3+ |
| **LG webOS 3.5-4.x (ARMv7)** | Legacy target (720p30, NDL v1) | Container-verified on **webOS 3.9.3** in Beanjar (`ndl-webos4` video/audio and live cloud stream). Real-TV verification for webOS 3.5-4.10.2 pending. In-app Bluetooth2 pairing on webOS 4.x only; 2017 `m16p` SoC direct NDL audio is disabled by SS4S (`m16plite` or later recommended) |
| **Samsung Tizen 5.5+ (2020+)** | Preview (`.wgt`, EMSS decode) | Container-built signed `.wgt` and headless Chromium WASM E2E verified for **Tizen 5.5 and 6.5** (Game Mode metadata on 6.5+). Physical Samsung TV hardware validation pending (beyond early community install/sign-in tests) |
| **Samsung Tizen 3.0-5.0** | Unsupported | Lacks WASM Player and Tizen Sockets |
| **Android TV / Google TV / Android (5.0+, API 21+)** | `v1.1.0` (universal `.apk`, `AMediaCodec`) | Container-built universal `.apk` (`armeabi-v7a`, `arm64-v8a`, `x86_64`, 16 KB page-aligned) verified on KVM Android TV API 36 emulator (live Cloud Gaming stream, live PiP, Home -> Background -> Resume recovery). Targets Sony Bravia, TCL, Philips, Hisense, Xiaomi, Nvidia Shield TV, Chromecast with Google TV, Onn, Fire TV (Fire OS 5+), and Android 5.0+ TVs, boxes, tablets, and phones. Physical Android TV / Sony Bravia hardware validation pending |

## Privacy and network

OpenXCloud has no backend, analytics, telemetry, or crash reporting. Signing out deletes
saved credentials from the app's private `conf/` directory.

- **OpenXCloud never sees or stores your Microsoft password.** Sign-in uses Microsoft's
  official OAuth Device Code flow on `microsoft.com/link`, tokens stay strictly local
  on-device, and all official release binaries are built publicly via GitHub Actions from
  this repository.
- Authentication, catalog, artwork, cloud streams, and Remote Play connect directly to
  Microsoft/Xbox endpoints.
- Remote Play WebRTC uses public STUN servers (Google and Cloudflare).
- Update checks read the fixed Homebrew manifest for the installed channel (Stable or
  Preview) from GitHub and send no account data or device identifiers. Both channels check
  automatically once per session after Home is idle. Update checks are notify-only and
  never self-install.
- Debug logging and the local diagnostics bridge are opt-in (`conf/debug` or `XS_DEBUG=1`)
  and listen on an app-private Unix socket only. See [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md).

Never publish tokens, account names, private IPs, or unredacted logs. Report vulnerabilities
privately per [SECURITY.md](SECURITY.md).

## Build from source

Run commands from the repository root:

```sh
# Verify host toolchain and third_party/install-host readiness
make doctor

# Core boundary check + hygiene gate + C++ host tests + Python packaging/E2E suites
make check

# ASan+UBSan and TSan concurrency/protocol suites
make test-san

# Deterministic 1080p and 720p host UI preview renders
make preview

# Fetch and build third-party deps (host, webos, tizen, or android)
ci/scripts/fetch-deps.sh
ci/scripts/build-deps.sh host
ci/scripts/build-deps.sh webos

# Build LG webOS IPK (release or side-by-side preview)
release/scripts/build-webos.sh "$(cat VERSION)"
release/scripts/build-webos.sh --preview

# Build signed Samsung Tizen 5.5+ WASM .wgt and run headless Chromium E2E (5.5 & 6.5)
release/scripts/build-tizen.sh "$(cat VERSION)"
e2e/tizen/e2e-tizen.sh --all-versions --assert-only

# Build signed Android & Android TV universal .apk (minSdk 21, 3 ABIs) and run KVM TV E2E
release/scripts/build-android.sh "$(cat VERSION)" --all-variants
e2e/android/e2e-android.sh --assert-only

# Build native Linux Desktop & Steam Deck binary, portable .tar.gz, and .AppImage
make desktop
release/scripts/build-desktop-linux.sh "$(cat VERSION)"

# Unified Podman workbench (host, tv, tizen-*, android-*)
ci/scripts/containers.sh host run -- make check
ci/scripts/containers.sh tizen-build build "$(cat VERSION)"
ci/scripts/containers.sh tizen-e2e run -- --all-versions --assert-only
ci/scripts/containers.sh tizen-install <TV_IP> dist/OpenXCloud_"$(cat VERSION)"_tizen.wgt
ci/scripts/containers.sh android-build build "$(cat VERSION)" --all-variants
ci/scripts/containers.sh android-e2e run -- --assert-only

# Incremental webOS preview build/install loop
e2e/preview/dev-preview.sh
e2e/preview/dev-preview.sh --watch
```

Development is trunk-based on `main`: feature and fix PRs target `main`, merging app changes
runs CI and publishes the rolling Preview channel, docs-only changes skip ARMv7 builds and
preview publishing, and `vX.Y.Z` tags on `main` trigger releases prepared with
`release/scripts/prepare-release.sh <X.Y.Z>`. See
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/NATIVE_APP.md](docs/NATIVE_APP.md),
[CONTRIBUTING.md](CONTRIBUTING.md), [docs/SEMVER.md](docs/SEMVER.md), and
[docs/HEXAGONAL.md](docs/HEXAGONAL.md).

## How OpenXCloud is developed &amp; contributing

OpenXCloud is built from the maintainer's product vision and architecture direction together
with an internally maintained private AI development factory, backed by strict automated host
tests, sanitizer suites, boundary/hygiene gates, container E2E checks, and code reviews.

**Human contributors, hardware testers, feature requests, and pull requests are warmly
welcome.** Real-TV testing (especially LG webOS 3.5-4.10.2, Samsung Tizen 5.5+, Android TV
/ Google TV / Sony Bravia, and physical Google Cast receivers), translations, UI polish, and
platform fixes make the biggest difference.

- **Report a bug, submit a hardware test report, or request a feature:** open a
  [GitHub Issue](https://github.com/batjeciftci/openxcloud/issues/new/choose).
- **Contribute code or docs:** start with [CONTRIBUTING.md](CONTRIBUTING.md),
  [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md), and [SECURITY.md](SECURITY.md).

OpenXCloud is free and open source; optional support is also possible via [GitHub Sponsors](https://github.com/sponsors/batjeciftci).

## Community

Russian-language overview and installation thread on webOS Forums:
[OpenXCloud on webOS Forums](https://webos-forums.ru/openxcloud-xbox-cloud-gaming-remote-play-t9495.html).

## Contact and licence

Questions: [info@batuhanciftci.nl](mailto:info@batuhanciftci.nl).

OpenXCloud is an independent, non-commercial hobby and community project. It is not
affiliated with, endorsed by, or sponsored by Microsoft/Xbox, LG/webOS, Samsung/Tizen, or
Google/Android. Compatibility references are nominative only. MIT licence ([LICENSE](LICENSE));
forked from [TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV). Third-party notices
are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and
[licenses/](licenses/). Release history is in [CHANGELOG.md](CHANGELOG.md).
