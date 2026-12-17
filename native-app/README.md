# OpenXCloud developer reference

Native C++17 LG webOS client for Xbox Cloud Gaming and Remote Play. No Chromium:
libdatachannel WebRTC, SS4S/NDL hardware decode, Opus to PCM audio, SDL2-webOS UI.

- App id: release `io.github.batjeciftci.openxcloud`; local preview
  `io.github.batjeciftci.openxcloud.preview` (title `OpenXCloud Preview`); binary:
  `bin/xcloud-native`
- Version: `0.3.0` (`1.0.0` is the first stable release; see
  [`VERSION`](https://github.com/batjeciftci/openxcloud/blob/main/VERSION))
- Targets: webOS 4.x ARMv7 (primary, NDL v1, 30 fps cap) and webOS 5+/11.x
  (`ndl-webos5`, up to 1080p60)
- Licence: MIT, forked from TDGalea/xbStreamTV; third-party notices in
  [`THIRD_PARTY_NOTICES.md`](https://github.com/batjeciftci/openxcloud/blob/main/native-app/THIRD_PARTY_NOTICES.md)
  and `licenses/`

## Source layout

Hexagonal ports-and-adapters architecture, enforced by CMake target boundaries and
`tools/check-core-boundaries.sh` (see
[`docs/HEXAGONAL.md`](https://github.com/batjeciftci/openxcloud/blob/main/docs/HEXAGONAL.md)):

| Path | Role |
|---|---|
| `core/domain/` | Pure C++17 semantic types: Game, GamePass, Console, Session, PlayerProfile, Gamepad, UiAction, StreamStats snapshot, errors. No OS/JSON/wire names, no atomics. |
| `core/ports/` | Port interfaces: Auth, SessionAuth, Catalog, Session, Signaling, Transport, media sinks, AudioDecoder, Input, Window, Storage, HTTP, Clock, Log, Artwork, Diagnostics, Update. |
| `core/application/` | Pure use cases/policy: catalog merge/multi-select AND filter facets/per-facet counts/search/recent, vertical grid scroll and lookahead window math, shell focus normalization, navigation focus, link-aware network policy/stream metrics/HUD formatting, paused-background suppression and NDL v2 audio fallback policy, settings policy, strict version/update decision and opt-in auto-check gate, max-2 paused-expiry toast queue, diagnostics redaction and semantic action validation/lease/rate limiting. |
| `adapters/protocol/xbox/` | Xbox anti-corruption layer: Auth (`AuthPort` + `SessionAuthPort`), `XboxCatalogClient`, `XboxArtworkClient`, libcurl `CurlHttpClient`, wire parsers/endpoints/SDP-ICE-control envelopes. |
| `adapters/protocol/update/` | Homebrew release manifest parser and `HomebrewUpdateClient : UpdatePort` over the fixed HTTPS `apps.json` URL with bounded timeout/redirects, strict TLS defaults, no tokens/device data and a fixed release-page URL policy. |
| `adapters/transport/webrtc/` | libdatachannel peer/session stream, data channels + input reports, RTP NACK/RTX/PLI recovery with bounded maps, `AudioDecoder` (Opus to PCM), partial `StreamSessionAdapter` bridge. |
| `adapters/platform/webos/` | SS4S/NDL `Ss4sSink`, `SdlWindow`, capability probe/output module selection, network link + UDP receive-buffer probe, `cloudgame_active`, app paths, Luna/Bluetooth pairing helpers, dev-only `executeOneShot` composite capture helper. |
| `adapters/platform/posix/` | `PosixLog` (`LogPort` + ring buffer) and `PosixClock` (`ClockPort`). |
| `adapters/input/evdev/`, `input/remote/`, `input/virtual/` | Raw evdev gamepad source/discovery; remote and Magic Remote scancode to semantic `UiAction`; dev-only virtual `InputSourcePort` for semantic UI automation. |
| `adapters/diagnostics/local/` | Opt-in local-only Unix-socket diagnostics bridge: bounded sanitized log ring, line-framed JSON protocol, state/screenshot/action commands, lease, rate limit and panic. Never binds TCP/LAN. |
| `adapters/ui/sdl/` | SDL renderer, theme tokens, screens/presenters, procedural icons/artwork, i18n table, artwork cache over `ArtworkPort`. |
| `adapters/storage/file/` | Atomic `0600` token/settings writes (temp+fsync+rename), JSON settings store, `FileStorage : StoragePort`. |
| `adapters/fake/` | Deterministic in-memory fakes for ports (host tests). |
| `app/webos/` | webOS composition root (`main_webos.cpp`): probes capabilities, wires ports/use cases/adapters, starts the diagnostics bridge only with the explicit debug opt-in, runs the UI loop. |
| `app/host/`, `app/preview/` | Desktop host protocol client and BMP UI preview renderer (not shipped). |
| `webos/app/` | Manifest and release icons staged into the IPK. |
| `tools/preview/` | Generated preview-build icons plus tracked deterministic host preview fixtures (`fixtures/`) used by `render-ui-preview.sh`. |

## Build

Requirements: CMake >= 3.16 + Ninja, Python 3, C++17 host compiler, and for TV builds the
webOS buildroot toolchain (`arm-webos-linux-gnueabi_sdk-buildroot`, `relocate-sdk.sh` run;
override with `WEBOS_TOOLCHAIN`). Run from `native-app/`:

```sh
./tests/run-host-tests.sh              # host tests + core/adapter boundary check
./tools/fetch-deps.sh                  # pinned third-party sources
./tools/build-deps.sh host             # desktop libdatachannel
./tools/build-deps.sh webos            # TV libdatachannel + static libopus (or "all")
cmake -S . -B build/host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/host --target xcloud-native-host
./tools/build-webos.sh "$(cat ../VERSION)"
# -> dist/io.github.batjeciftci.openxcloud_<version>_arm.ipk, dist/apps.json, dist/full_description.html, homebrew/apps.json
./tools/build-webos.sh --preview 0.1.11
# -> dist/io.github.batjeciftci.openxcloud.preview_0.1.11_arm.ipk (local preview build)
./tools/tv-install.sh dist/io.github.batjeciftci.openxcloud.preview_0.1.11_arm.ipk
# -> side-by-side preview install; release IPK install command is unchanged
```

- Third-party ARM code is built with `-O1`/`-O2`, never `-O3` (GCC 12 hangs in
  `libdatachannel/src/plihandler.cpp` at `-O3`).
- `xcloud-native` links `-static-libstdc++ -static-libgcc -Wl,--gc-sections
  -Wl,--disable-new-dtags` with DT_RPATH `$ORIGIN/../lib`; bundled SDL2, curl, OpenSSL and
  SS4S modules resolve from `../lib`.
- `tools/make-ipk.sh` writes the ar/tar/gzip with Python for BusyBox compatibility, derives
  the package/app directory and IPK basename from the staged `appinfo.json` id, and ships
  `conf/` as `root:5000` mode `1770`. `appinfo.json` `main` is the ELF binary itself.
- `tools/make-homebrew.sh` writes the webosbrew `HomebrewRepository` schema, sets the
  repository package's `fullDescriptionUrl` to the hosted `full_description.html`, and derives
  `ipkUrl` from the release tag unless a URL base is passed; it validates the IPK filename
  plus the app/package ids inside `data.tar.gz` (`appinfo.json`, `packageinfo.json`) and
  `control.tar.gz` (`Package`) against the release id
  `io.github.batjeciftci.openxcloud`, rejecting preview (`.preview`) or mismatched IPKs even
  if the file is renamed. Release builds copy `homebrew/full_description.html` to
  `dist/full_description.html`; the single-app manifest keeps manifest fields only.
- Preview builds accept `--preview` in any position (or `PREVIEW_BUILD=1`), for example
  `./tools/build-webos.sh --preview 0.1.11` or `./tools/build-webos.sh 0.1.11 --preview`.
  They install side by side with the release app under app id
  `io.github.batjeciftci.openxcloud.preview` and title `OpenXCloud Preview`, stage the
  diagonal PREVIEW icons from `tools/preview/`, and produce
  `dist/io.github.batjeciftci.openxcloud.preview_<version>_arm.ipk`. Staging patches only the
  staged `build/stage/appinfo.json`; `webos/app/appinfo.json`, release icons, the release app
  id/title/package path and `dist/io.github.batjeciftci.openxcloud_<version>_arm.ipk` stay
  untouched. `appinfo.json` and package metadata keep the numeric `<version>` because webOS
  does not register hyphenated prerelease versions such as `0.1.11-preview`; the legacy
  `0.1.11-preview` positional argument is accepted, stripped to `0.1.11`, and enables preview
  mode. An empty positional version argument is rejected with usage (exit 2) instead of
  falling back to the repository `VERSION`; omit the argument to use `VERSION`. Preview builds
  skip Homebrew manifest generation, so preview ids never reach `homebrew/apps.json` or release
  manifests. `tools/tv-install.sh` derives the app id from the IPK filename prefix, so the same
  command installs release or preview IPKs. Preview app data lives in its own `$HOME/conf`
  directory (for example
  `/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud.preview/conf`),
  isolated from release tokens/settings: sign in separately in the preview app or
  deliberately seed local test credentials, never print secrets, and leave release data
  untouched. Both IPKs ship `conf/` as `root:5000` mode `1770`. Preview builds also compile
  the preview flag into `xcloud-native`: profile text identity becomes `Player#1234` /
  `Alex Example` with an empty real name, while the real avatar photo URL is still retained by
  the preview app; linked consoles become `Living Room`, `Bedroom`, `Studio`. Real tokens and
  catalog requests still use the signed-in account so games and sessions work, but no real
  gamertag, display/real name, or console name reaches the UI, diagnostics labels, or logs.
  Preview UI readback screenshots leave the placeholder account text unmasked and record
  `preview placeholder text identity unmasked (avatar retained)` in the screenshot `note`;
  release builds keep account-chip masking and screenshot refusals unchanged. This preview
  behavior is not a publication exemption: authoritative verification/reference screenshots
  follow [`docs/DIAGNOSTICS.md`](https://github.com/batjeciftci/openxcloud/blob/main/docs/DIAGNOSTICS.md)
  (live TV with real catalog/library/console/game data and PII removed/masked, including
  personal avatar photos; host fixture renders are development smoke/layout checks only).
- `tools/render-preview-icon.py` regenerates `tools/preview/icon.png` (80x80) and
  `tools/preview/icon_large.png` (130x130) from the release icons with the diagonal bright
  blue PREVIEW ribbon. It needs Python 3, Pillow and Liberation Sans Bold (override with
  `--font`); generated PNGs are committed so builds need no image tooling. See
  [`brand/README.md`](https://github.com/batjeciftci/openxcloud/blob/main/brand/README.md).
- `tools/render-ui-preview.sh` renders deterministic 1080p/720p BMP UI previews on the host
  for fast development smoke/layout checks only; they are not authoritative reference
  captures. With no extra arguments it uses the tracked fixture set in
  `tools/preview/fixtures/` (`art0..19.png`, matching `hero0..19.png` and `avatar.png`) plus
  `webos/app/logo.png`; pass explicit avatar/logo/art paths to override them. See
  `docs/DIAGNOSTICS.md` for the screenshot and privacy policy.
- `tools/xc-diag` and `tools/xc-diag-scenario` drive the opt-in local diagnostics bridge over an
  SSH Unix-socket tunnel and save sanitized artifacts under `.local/` only; see
  [`docs/DIAGNOSTICS.md`](https://github.com/batjeciftci/openxcloud/blob/main/docs/DIAGNOSTICS.md).

Dependency provenance: libdatachannel v0.25.0, SS4S @ `dfba721`, Opus v1.5.2,
webosbrew/SDL-webOS 2.30.12-webos.5, stb, Nayuki qrcodegen v1.8.0; licences are staged
into the IPK.

## Protocol reference

### Auth and tokens

- Device code: `POST login.microsoftonline.com/consumers/oauth2/v2.0/devicecode` with public
  client `1f907974-e22b-4810-a9de-d9647380c97e` (override with `XS_CLIENT_ID`); QR uses
  `verification_uri?otc=<code>`. Poll token endpoint; handle `authorization_pending`,
  `slow_down` (+5 s), `expired_token`; persist rotated refresh tokens atomically.
- XBL user authenticate to XSTS for `http://gssv.xboxlive.com/`. Cloud offerings `xgpuweb`
  and `xgpuwebf2p` are both kept and catalogs merged; region lists/preference are stored
  in `$HOME/conf/tokens.json` (0600, temp+fsync+rename). Remote Play uses the `xhome`
  offering token. Changing cloud region drops cached cloud tokens on the next login unless a
  live session is pinning them, in which case the change applies when that session ends.
- Long Play Token on `ReadyToConnect`: scope
  `service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN`, then
  `POST {session}/connect {"userToken":"<lpt>"}`.

### Catalog and sessions

- `GET {base}/v2/titles` per offering token (`Authorization: Bearer`, `X-Gssv-Client:
  XboxComBrowser`), parse `titleId`, `details.productId`, name/product name fallbacks,
  badges (Game Pass / Free / Owned / Early access), dedupe and sort;
  `/v1/waittime/{titleId}` best-effort.
- Start: `POST {base}/v5/sessions/cloud/play` with browser/xbox.com `X-MS-Device-Info`
  (`os.name` `android` = 720p, `windows` = 1080p, opt-in `tizen` = 1080p HQ) and body
  `titleId`, settings (`nanoVersion: V3;WebrtcTransport.dll`, `locale`, timezone,
  `osName`, `useIceConnection: false`). Remote Play: `POST {xhomeBase}/v5/sessions/home/play`
  with `serverId` and empty `titleId`; consoles from `GET {xhomeBase}/v6/servers/home`.
- State polling every 1 s on `{session}/state`: `Provisioning`, `WaitingForResources`
  (queue text), `ReadyToConnect` to LPT `/connect`, `Provisioned`, `Failed`; max 300 s,
  cancellable. `transferUri` switches session host; `sessionPath` may be relative/absolute.
  `/configuration` supplies keepalive interval (clamped 5 to 120 s); keepalive `POST
  {session}/keepalive`; `DELETE {session}` on stop/exit and failed starts.
- One active session at a time: the app resolves the requested `PlaySource` plus opaque
  game/console id against the active target. Re-selecting the same target resumes the live
  session (including from PiP) without a new backend session; a different target stops the old
  session first (threads joined, `DELETE` best-effort, auth unpinned, sink closed) before the
  next start, and failed starts roll back any created port session.

### WebRTC, media and input

- libdatachannel peer with public STUN servers (Google/Cloudflare); SDP offer posted to
  `{session}/sdp` with configuration versions (chat 1/1, control 1/3, input 1/9, message 1/1,
  reliable/unreliable input 9/9). Explicit bitrate patches the offer video section with
  `b=AS:<kbps>`; transceivers are audio mid 0 (Opus PT 111) and video mid 1 (H.264 PT 99
  `42001f`, 101 `42e01f`, 103 `4d002a` Main L4.2 + RTX pairs 100/102/104). Auto prefers
  Main for 60 fps with Baseline fallback; Compatibility offers Baseline only.
- Local candidates POSTed as JSON strings; remote candidates polled via `{session}/ice`
  (objects or strings, `a=` stripped, `end-of-candidates` ignored). Prefer IPv6 reorders
  mixed-family candidates IPv6-first with descending priorities, keeping IPv4 fallback.
  xHome Teredo candidates expand to embedded IPv4 host candidates.
- Media path: `H264RtpDepacketizer` <- `RtpRecovery` (RTT/gap-aware NACK, RTX, bounded reorder and
  missing maps, in-order release, PLI) <- `RtcpReceivingSession` <- paused media gate (drops
  incoming RTP/RTCP while backgrounded before RTCP reports/REMB and recovery run); Opus depacketizer
  to software `AudioDecoder` to PCM at NDL. `Stream` owns the internal 5 s keyframe, 3 s
  REMB/adaptive bitrate and configured keepalive loop; Auto bitrate uses a capability profile:
  capable 1080p60 sessions (1920x1080 at >=60 fps) get a 20 Mbit/s ceiling on Ethernet/unknown
  and Wi-Fi, with Wi-Fi starting at 15 Mbit/s and ramping to 20 on clean links, while legacy
  profiles keep 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi. Loss and delivery-gap reductions
  (delivery gaps crossing the 3 s window boundary are preserved), the 2.5 Mbit/s floor and
  clean-link ramp apply unchanged; explicit user caps stay authoritative.
  `StreamSessionAdapter`'s `SignalingPort`/`TransportPort` methods are a residual bridge
  (no-op/empty/failure stubs; see `docs/HEXAGONAL.md`); start/stop, background/PiP forwarding,
  keyframe requests, stats snapshot and network-trouble state are wired.
- Data channels: message handshake (`Handshake` / `HandshakeAck` with random UUID),
  control `authorizationRequest` + `gamepadChanged`, input 15-byte `ClientMetadata`,
  six message envelopes (systemUi, install id, orientation, touch input, capabilities,
  dimensions), and 60 Hz input reports (14-byte LE header + gamepad/metadata payload).
  Inbound `serverInitiatedDisconnect` warnings and `ShowMessageDialog` are acknowledged
  with `TransactionComplete`; `ServerMetadata`/`Vibration` are parsed for diagnostics.
- SS4S/NDL: video opens on the first IDR/SPS keyframe with configured hints; Annex B AUs
  feed hardware decode (`FRAME_START|FRAME_END`, `KEYFRAME`). Live PiP moves the hardware plane
  via runtime-resolved `NDL_DirectVideoSetArea`; if that fails the app pauses the stream and
  shows the paused card. Paused/background sessions drop incoming media/RTCP before
  `RtcpReceivingSession`, suppress periodic/ad-hoc keyframes, adaptive windows, REMB and audio
  decode/feed end-to-end through `SessionUseCase` -> `StreamSessionAdapter` -> `Stream` (and
  `Ss4sSink`), while the internal keepalive loop continues; resume clears background, re-applies
  the current bitrate cap once and requests one keyframe. On NDL v2
  combined audio+video wait, a bounded fallback opens audio proactively, reloads video-only if
  audio is unavailable, or fails cleanly after the deadline. Opus to PCM is fed to NDL with
  bounded backlog trimming; `SS4S_PlayerSetWaitAudioVideoReady` is enabled on NDL v2. Output
  modules `ndl-webos4` and `ndl-webos5` are selected at runtime from the TV webOS version and
  shipped in `lib/`.
- Input: raw `/dev/input/eventN` only (never `js0`), evdev capability discovery (works without
  sysfs, accepting Xbox 360/XInput dongles and custom-named Bluetooth pads), up to 4
  pads in parallel (combined in each 60 Hz input report on one ordered channel), hotplug, ghost
  pad filtering, DualSense/DS4 legacy HID remap on webOS 4, remote scancodes mapped to semantic
  `UiAction` / gamepad bits, PlayStation prompt detection.

### UI, settings and platform rules

- Screens: sign-in QR/code, Home (full-bleed 16:9 selected-title hero, five square art-only
  "Jump back in" cards, reference-style lower row with one double-width primary card plus
  fixed singles for consoles or featured cloud titles; console cards show type icons and
  labels), Library (Home-style five-column square card grid with continuous vertical scrolling,
  pinned inline search field, on-screen keyboard overlay, multi-select AND facets Recently
  played / All games / Game Pass / Cloud gaming / Free to play / Owned, and per-facet counts),
  Consoles (wide Remote Play cards with Series X/S/One/generic icons and type labels), Search
  folded into Library, floating Guide sidebar, Profile menu, floating Settings window,
  Controllers/pairing, connecting/queue, error, transparent Session Guide, HUD, log overlay,
  idle warning and floating PiP.
- Localization: all visible strings via `xs::i18n::tr("English source")`; languages `en`,
  `nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`, with English fallback. Settings offers
  System plus all ten supported locales.
- Settings (`conf/settings.json`, atomic JSON store): video quality Auto/720p/1080p/1080p
  HQ, frame rate Auto/60/30, max bitrate Auto/fixed, video codec Auto/Compatibility/Higher
  quality, cloud region Auto/discovered, prefer IPv6, audio buffer, stream language, HUD,
  session logs, controller layout/deadzone, Check for updates, Automatic update check
  (opt-in, default off, preview builds disable automatic network checks), restore defaults
  (confirmed), sign out (confirmed). Settings opens on row 0 every time. Check for updates
  compares the build's `XC_APP_VERSION` against the published Homebrew release package id
  (`io.github.batjeciftci.openxcloud`; preview ids ignored), shows up-to-date / available
  (latest version + release page action) / error status dialogs in all locales, and can open
  only the release page URL built from the validated version via webOS Luna browser launch
  (falling back to Homebrew Channel guidance). Update checks never download/install, never
  send tokens, account data, device IDs or query secrets, and remote JSON URLs are never
  opened. Manual checks show the status dialog; automatic checks never open a dialog, run at
  most once per app session after Home is idle with no active streaming/PiP session, and only
  show the floating toast once per available version. The floating toast overlay on
  Home/Library/Consoles/Settings uses the pure max-2 deduped queue with 5 s TTL paused while
  hidden by modals/overlays/dialogs/full-screen screens, avoids the Settings panel and PiP dock,
  wraps text, never captures input/focus, and is hidden in full-screen
  Streaming/Busy/SignIn/Pair/Error.
- Shell navigation: the top bar has Guide/brand, centered Home / Consoles / Library icons,
  Controllers and profile avatar. The Guide button opens or toggles the Guide sidebar; LB/RB
  (remote CH+/CH-) cycle header entries and Settings categories; in the Library grid LB/RB
  (remote CH+/CH-) jump the visible vertical viewport while D-pad Up/Down moves rows and
  PageUp/PageDown auto-scroll keeps focus visible; Confirm opens the selected destination; Back
  closes overlays, dialogs or returns from Library/Consoles. Guide/Profile Search rows open
  Library with the inline search field focused and keyboard ready; query and filters are
  retained. Profile opens a rounded menu with outside-click, Close pill and Back dismissal;
  Settings opens as a floating window over dimmed Home.
- Platform rules: webOS 4 uses NDL v1/30 fps cap; webOS 5+ up to 60 fps;
  `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` is set only on webOS >= 8.3 while streaming and never
  on webOS 4; legacy Bluetooth2 pairing and scanning are used only on webOS < 5, while modern
  TVs show the TV Bluetooth settings guidance and ignore legacy pairing keys.
- Profile/UI never displays the Microsoft account email; only gamertag, display name,
  real name and gamerpic are used. `Game.cloud_playable` defaults false and honors explicit cloud
  availability flags first; absent flags fall back to cloud-catalog access facts (Game Pass
  program/entitlement, ownership or free-to-play) and duplicate Game records merge access facts
  across scopes. Explicit-negative and unconfirmed titles stay out of Home shelves, are marked
  unavailable in Library, and cannot launch a cloud session.
- Logging is local and opt-in: `conf/debug` or `XS_DEBUG=1` enables debug level and writes
  `/tmp/xcloud-native.log`. The same opt-in starts the local-only diagnostics bridge on
  `$HOME/conf/diagnostics.sock` (mode 0600, Unix socket only, never TCP/LAN). It provides
  sanitized logs/state snapshots, semantic UI automation through a virtual `InputSourcePort`
  serialized by an exclusive TTL lease and 120 ms action rate limit with panic/resume, and
  redacted UI or optional full composite screenshots; no telemetry, external connection or
  backend is added. See `docs/DIAGNOSTICS.md` for the CLI, SSH tunnel, privacy rules,
  lease/rate-limit/panic and screenshot caveats. Debug logs may contain console/game names and
  Bluetooth details; never paste unredacted logs or tokens into public issues.

## Verification

```sh
cd native-app && ./tests/run-host-tests.sh
```

Current host suite: **1648 C++ checks, 0 failures** across six host binaries plus **29 CLI
checks** and the preview/release packaging identity test (protocol wire parsing + catalog
merge/recent, multi-select AND filters/facet counts, vertical grid scroll and lookahead
windows, shell focus normalization, preview identity + sign-in/session/navigation use cases +
fake ports + input layout/deadzone + gamepad discovery + session URLs/SDP + UUID; pure
application tests including session intent resolution, single active session replace ordering,
start rollback and stop clearing, paused-background/audio fallback policy, text-wrap truncation
edge cases, and locale selector/fallback plus Settings category translations against the real
`i18n.cpp`; update version policy `0.2.10 > 0.2.9`, invalid/prerelease rejection, fixed
release-page URL and automatic-check gate, toast queue TTL/dedupe/max-2/paused-hidden expiry,
Homebrew `apps.json` fixture parsing (release id only, preview id ignored, malformed/missing
handling), backwards-compatible settings JSON and all new update translations; P0 network
policy, stream metrics (including cross-window delivery gaps), recovery timing, pause/resume
control and HUD formatting/redaction tests; production `Ss4sSink` test proving background
frames do not request keyframes; diagnostics redaction/ring/framing/action/lease and
Unix-socket request/timeout tests including update JSON fields plus mock-bridge CLI
wait/scenario tests).
`tools/check-core-boundaries.sh` verifies core purity and rejects adapter-to-adapter includes
except the documented `transport/webrtc -> protocol/xbox` edge; CMake target
`check-core-boundaries` runs it before building `xc_core`. Cross-build with the webOS toolchain
produces the IPK under `dist/`; device behaviour (NDL, evdev, Bluetooth2, SDL lifecycle) is
verified on a TV or reported as not device-tested.
Legacy webOS 4.10.2 TV end-to-end verification remains the
1.0.0 release gate; the owner reports fluent operation on LG 55SM8600PLA (webOS 4.10.2), while the
formal feature matrix and real-TV update checker/toast checks remain pending. webOS 11.2.0 on LG
OLED65G45LW has been verified for install, sign-in, catalog, cloud/Remote Play streams, DualSense
input, overlay and background resume.
