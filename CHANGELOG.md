# Changelog

All notable changes to this project are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project
adopts [Semantic Versioning](https://semver.org/) from the first public release
(see [`SEMVER.md`](docs/SEMVER.md)). The first public pre-release is `0.1.0`;
`1.0.0` remains the first stable release once the legacy webOS 4 TV is verified.

## [Unreleased]

### Added

- Manual Remote Play console management: a **Restart Xbox** action in the Remote Play stream menu
  (Cloud menu unchanged) with a destructive confirmation modal that stops the current session and
  sends the SmartGlass `Power`/`Reboot` command through a new `ConsoleControlPort` and the existing
  Xbox Live/XSTS token flow, then returns Home with a result dialog and catalog refresh. Host
  tests cover the command body and SmartGlass status parsing.
- Opt-in, local-only diagnostics/preview bridge for development, bug fixing, worker reviews and
  screenshot capture: narrow `DiagnosticsPort` in `core/ports`, pure redaction and semantic action
  validation/lease/rate-limit helpers in `core/application`, and `adapters/diagnostics/local`
  listening only on an app-private mode-0600 Unix domain socket (`$HOME/conf/diagnostics.sock`).
  Off by default; starts only with the existing `conf/debug` or `XS_DEBUG=1` developer opt-in, with
  zero telemetry, zero external connections and no first-party backend. Enabled resources are
  bounded (512-entry sanitized log ring, 2048-byte messages, 8 KiB request frames, 8 clients, 16
  queued main-thread requests, 64 virtual input events). Commands cover sanitized log tail/query,
  state snapshots, markers, redacted SDL UI readback and optional webOS full composite capture via
  the platform `executeOneShot` service; tokens, bearer credentials, auth/device codes, emails,
  gamertags/account fields, IPv4/IPv6/MAC addresses, serials, URL query strings and long opaque
  tokens are redacted before exposing anything.
- Dev-gated semantic UI automation contract over the same local socket: `state` returns screen,
  modal/dialog, focus path, visible actions with stable semantic IDs/labels, loading/busy/error
  state, settings values, stream stats and input capabilities; `act` accepts strictly validated
  `up/down/left/right/confirm/back/exit/menu/page_up/page_down`, `tab`/`filter` targets and
  logical-canvas pointer move/click. Actions go through the production input/application path via a
  debug `InputSourcePort` adapter (`adapters/input/virtual`) and the existing `on_key`/stream
  gamepad/pointer hit-target paths, not direct app-state mutation. Exclusive TTL lease serializes
  workers, actions are rate limited (120 ms), and `panic`/`resume` drop queued input, release the
  lease and stop the active session or busy job safely.
- Host-side `tools/xc-diag` CLI and `tools/xc-diag-scenario` runner with timeout-bounded
  `wait-state`/`wait-screen`/`wait-idle` primitives, deterministic checkpoint capture (sanitized
  state + logs + screenshot), example scenarios under `tools/diagnostics/scenarios/`, and
  enforcement that every artifact stays inside the git-ignored `.local/` directory. Documented SSH
  Unix-socket tunnel use and privacy rules in `docs/DIAGNOSTICS.md`; README, developer reference,
  UI preview guide, architecture doc and security scope updated. UI screenshots mask the Home
  account chip and refuse sign-in, pairing and visible-log screens; deterministic `ui_preview`
  fixtures remain the primary source for marketing screenshots.
- Focused host tests for diagnostics redaction, bounded log ring, JSON/BMP/base64 framing, action
  validation/bounds, lease/rate-limit transitions, local Unix-socket request limits/timeouts and
  CLI wait/scenario artifact handling; host suite now 747 C++ checks across five binaries plus 29
  CLI checks.
- P0 network tuning and HUD metrics: capability-first Auto bitrate with explicit user caps
  authoritative: capable 1080p60 sessions use up to 20 Mbit/s on Ethernet/unknown and Wi-Fi
  (Wi-Fi starts at 15 Mbit/s and ramps to 20 on clean links), while legacy profiles keep
  15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi; loss and delivery-gap adaptation, a 2.5 Mbit/s
  floor and clean-link ramp apply unchanged; RTT/gap-aware NACK wait bounds and bounded reorder/
  missing maps; startup UDP receive-buffer and link-type probes; a seven-line Performance HUD and
  debug stats showing ping over the data channel, cap and reason, delivery gap (max/p95), jitter,
  loss, RX buffer, keyframe age, queues and module-reported video lag; a one-time Wi-Fi stall hint
  suggesting Ethernet or a lower bitrate. Host tests cover the pure policy, estimator, recovery
  timing and HUD formatting/redaction.

- Hexagonal / ports-and-adapters source layout: pure C++17 `core/domain`,
  `core/ports` and `core/application`, Xbox protocol anti-corruption layer
  (`adapters/protocol/xbox`), WebRTC transport (`adapters/transport/webrtc`),
  webOS platform adapters (SS4S/NDL sink, capability probe, `cloudgame_active`,
  Luna/Bluetooth helpers), evdev/remote input adapters, SDL UI adapter, atomic file
  storage/settings store, deterministic fake ports, and composition roots under `app/`.
- CMake target boundaries per ring with `xc_core` limited to `core/` include paths and a
  `check-core-boundaries` target/script rejecting forbidden includes, OS I/O and wire
  vocabulary in core.
- Host application tests using deterministic fake ports (catalog merge/search/recent,
  sign-in lifecycle, cloud/console session start/stop/background/PiP, navigation focus,
  auth/session/storage/clock/window fakes, production i18n and media-sink policy): 747 C++ checks
  across five binaries total (plus 29 CLI checks) including diagnostics bridge and P0 network
  policy tests.
- `tools/render-ui-preview.sh` for deterministic host UI preview rendering from the new
  `app/preview/` + `adapters/ui/sdl/` paths; PiP hole alpha verified at 1080p and 720p.
- Atomic `0600` settings persistence (`adapters/storage/file`, temp+fsync+rename) and
  `StoragePort`/`HttpPort`/`AuthPort`/`CatalogPort` interfaces with adapter implementations.

- Cloud and Search are combined: the Cloud tab has an integrated search field with the
  remembered query/results for the session and opens the on-screen keyboard directly. The
  top navigation is now Cloud / Consoles / Settings; Settings opens straight from its tab
  with no promo screen, and the Cloud/Consoles tabs switch directly.
- Confirmation dialogs for quitting the app from Home (Back/Exit) and for ending a session
  or quitting from the in-stream Guide menu. Dialogs are navigable with D-pad, gamepad
  A/B and the Magic Remote pointer; Back resumes an active PiP session instead of prompting.
- Better xCloud-inspired streaming controls in Settings: Video codec
  (Auto / Compatibility / Higher quality), Cloud region (Auto or a discovered xCloud
  offering region), Prefer IPv6 server candidates, and 1080p HQ (requests the Tizen
  device profile; some Xbox 360 titles may not support it). Auto defaults remain
  1080p/60 + adaptive bitrate on modern TVs and 720p/30 on webOS 4.
- H.264 offers now include Main profile level 4.2 (PT 103 + RTX 104) alongside Baseline
  420/42e for 60 fps streams; Compatibility restricts offers to Baseline and Auto keeps
  Baseline as fallback. The negotiated profile/level is shown in the Performance HUD.
- Artwork caching: downloaded images are persisted under `cache/art-cache` with a bounded
  disk budget (48 MB modern, 20 MB legacy), decoded off the UI thread, and evicted through
  the existing LRU texture cache. The UI caches shapes, icons, gradients and text with
  bounded LRU tables; search query/results and catalog state survive tab/search switches.
- New/changed labels, hints, dialogs, statuses and error messages are translated for all
  ten supported languages (English fallback remains for long settings explanations).

- Preview-build mode for local TV testing: `native-app/tools/build-webos.sh --preview <version>`
  (also `PREVIEW_BUILD=1` or a legacy `<version>-preview` argument) stages a diagonal bright blue
  PREVIEW ribbon over the webOS `icon.png` (80x80) and `icon_large.png` (130x130) from committed
  `native-app/tools/preview/` assets generated by `tools/render-preview-icon.py`. Preview IPKs
  keep the `-preview` marker only in the filename while `appinfo.json` and package metadata use
  the numeric base version, and preview builds do not update Homebrew release manifests. Release
  icons in `native-app/webos/app/` remain unchanged.

### Changed

- Reorganized the native client into documented hexagonal rings; obsolete prototypes
  (`poc/`, `decode_test.c`) removed. `docs/HEXAGONAL.md` now documents the implemented
  tree, CMake targets, dependency rules and wire↔domain mapping; READMEs and preview docs
  compacted around one source of truth per topic.
- Account profile/UI no longer displays or persists the Microsoft account email; the
  account chip uses gamertag/display/real name and gamerpic only.
- Settings are stored atomically via the storage adapter; search/filter/recent merging
  lives in `core/application` and is covered by host tests.

- Console UI restyled around one neutral ink ramp, quiet chrome and a single green accent:
  white focus rings on surface steps, plain typography, no colored glows or icon tiles, and
  game artwork carries the color. Home, Consoles, Settings, Controllers, Search, sign-in,
  busy/error, Session Guide, HUD, PiP and idle screens share the same visual system.
- Bigger TV-distance typography and clearer active/selected states through surface steps,
  fills and contrast instead of decorative borders; 720p and 1080p layouts stay responsive,
  with ellipsis/wrapping for long translations.
- Pointer hover is supported on Magic Remote/mouse targets without stealing D-pad/gamepad
  focus; the pointer clears hover on navigation input and hides after 3 seconds idle.
  Clicking the floating PiP window resumes the session and blocks click-through.
- PiP browsing is now a compact floating window in the bottom-right corner instead of a fixed
  right rail, so pages keep their full width while a stream stays visible.
- Video quality now defaults to Auto (1080p on webOS 5+, 720p on webOS 4; Remote Play stays
  720p on webOS 4), joining Auto frame rate (60/30 by TV) and adaptive Auto bitrate. Existing
  saved 720p/1080p choices still load; new/restored defaults pick Auto. Settings persistence
  adds `video_codec`, `cloud_region` and `prefer_ipv6`; `1080p` remains the standard browser
  profile and `1080p-hq` is opt-in.

### Fixed

- Gamepads stay registered for the whole session while browsing PiP/Home/Settings or the
  in-stream menu, reporting neutral input instead of removing/re-adding pads; returning to
  the stream no longer triggers the Xbox remote-play-started notification or leaks held
  navigation input into the game.
- Preview IPK install/launch on webOS: `appinfo.json` and package versions now stay numeric
  (`0.1.11` instead of `0.1.11-preview`), because webOS does not register or launch apps with
  hyphenated prerelease versions. `tools/build-webos.sh` rejects non-numeric versions and
  normalizes legacy `-preview` arguments.
- Modern webOS 5+ stutter/startup cleanup: SS4S/NDL v2 now waits for both audio and video
  streams before loading the combined media pipeline (`SS4S_PlayerSetWaitAudioVideoReady`),
  avoiding the unload/reload when audio opens just after video; video feed `NOT_READY` or
  keyframe errors now wait for a fresh IDR instead of feeding delta frames into an unloaded
  or out-of-sync decoder.
- Prevented service-side resolution drops by capping the frame metadata decode-stage
  timestamp delta at 10 ms in the 60 Hz input report (same guard as Better xCloud's
  patchStreamMetadata).
- SDP `b=AS:` bitrate patching now preserves CRLF/trailing-newline layout and inserts the
  media-level line after `i=`/`c=` per RFC 4566; adaptive REMB evaluation runs every 3 s.
- Error screen no longer draws the legacy duplicate hint line; the OK action label is
  contextual (Try again / Reconnect / Back).
- Empty console lists now return focus to the tabs instead of an invalid index; artwork
  results dropped by backpressure release their request key so covers can retry.
- Fixed Home three-way tab navigation: Confirm on Consoles selects Consoles, Right from
  Consoles focuses the Settings entry tab, and Confirm there opens Settings; hints match
  the reachable cursor. Settings opens on row 0 and confirms Restore defaults.
- Fixed Spanish activation in i18n (only en falls back to English); the Settings language
  selector now offers System plus all ten locales. Cursor idle hide still runs after key
  input, search artwork requests use the current result page, and paused PiP fallback no
  longer floods keyframe requests.
- Production webOS wiring now uses the port/use-case adapters (SignInUseCase,
  CatalogUseCase, SessionUseCase via StreamSessionAdapter, FileStorage, CurlHttpClient,
  XboxArtworkClient, SdlWindow, PosixClock, PosixLog, AudioDecoder/Ss4sSink), with
  sibling-adapter includes removed except the documented transport -> protocol edge.
- Cloud region changes defer while a live session pins tokens; background stream loop
  errors end the session safely; NDL v2 combined audio/video wait has a bounded audio-open
  fallback so video loads or fails cleanly. Diagnostic log files are debug-only
  (XS_DEBUG=1 or conf/debug), and privacy docs list STUN and Store catalog traffic.
- Paused/background sessions now drop incoming media/RTCP before `RtcpReceivingSession`,
  suppress periodic/ad-hoc keyframe requests, adaptive windows, REMB and audio decode/feed
  end-to-end through `SessionUseCase` -> `StreamSessionAdapter` -> `Stream` (and `Ss4sSink`),
  while Stream's internal keepalive loop continues; resuming clears background, re-applies the
  current bitrate cap once and requests one keyframe. Policy, media-sink, session-use-case and
  pause-control host tests cover this path.
- Delivery gaps crossing the 3 s adaptive metrics window are preserved (the arrival baseline resets
  only on session/pause/reset paths), so a stall spanning a window boundary still reaches the gap
  guard and one-time stall hint. Host estimator tests cover cross-window gaps and p95.
- Debug state snapshots are safe while a session is still starting: `Stream::stats` and
  `recovery_stats` publish the recovery estimator under a mutex instead of racing `setup_peer`.
- Resuming a paused PiP session no longer sends duplicate keyframe requests; the sink queues one
  request consumed by the stream loop.

### Better xCloud mapping

Implemented natively: region selection (offering regions only, no VPN/region bypass),
preferred game language (Stream language), H.264 profile preference (420/42e/4d), target
resolution including 1080p HQ (Tizen profile), maximum bitrate (SDP `b=AS:` + REMB) with
adaptive Auto, prefer IPv6 server candidates (priority ordering with IPv4 fallback),
prevent resolution drops (metadata decode-time cap), hide idle cursor, simplified native
stream menu and controller-friendly navigation. Not applicable/browser-only: Xbox splash
video skip (no web splash video), DOM/animation reduction, social/analytics blocking,
browser video filters/renderer choices, touch controller, mouse/keyboard emulation, volume
boost and post-stream feedback dialog. No fake toggles were added.

## [0.1.10] - 2026-12-15

### Fixed

- IPK files now carry real build timestamps instead of 1970-01-01 (`make-ipk.sh` uses
  `SOURCE_DATE_EPOCH` when set, otherwise build time), so webosbrew's package verifier and TVs
  accept the package without the epoch-dated-file error.
- Drop the `ss4s-ndl-esplayer` module from the shipped package: it targets webOS 2.2-3.5 and
  failed the webosbrew compatibility check against every webOS 4+ firmware. The app supports
  webOS 4+ via `ndl-webos4` and `ndl-webos5`.
- Publish a single-app manifest (`io.github.batjeciftci.openxcloud.manifest.json`) alongside
  `apps.json` for submission to the central webosbrew apps repository.

## [0.1.9] - 2026-12-15

### Changed

- TV-ready, responsive UI: larger typography, focus rings, rows, buttons and keyboard keys; 5-column
  game grid (10 titles per page, wider cards); 5 search results per page; layouts now derive margins,
  widths, header/footer anchors from the renderer canvas instead of fixed coordinates.
- Density-aware text rasterisation: labels on 720p-class UI planes never rasterise below 14 output
  pixels, and 4K-class UI planes get a small TV-size boost.
- Performance HUD now shows the live video bitrate cap and recovery PLI count, and reports the cap
  instead of only the target frame rate.

### Fixed

- Occasional Wi-Fi stutter: packet-loss recovery now feeds an adaptive REMB bitrate cap (reduces to
  75% of current/measured bitrate on >=2% missing RTP packets, floor 2.5 Mbit/s, climbs 10% every
  15 s of clean link up to the configured cap or 15 Mbit/s in Auto).
- Packet-loss keyframe requests could be delayed by up to 1 s when the notification raced with the
  background wait; the wakeup is now signalled under the wait mutex.
- Physical-controller paths no longer mark input dirty on unchanged state, avoiding 125 Hz SCTP
  input-report flooding during analog jitter/duplicate events.
- Session log overlay refresh is throttled to 200 ms instead of locking/copying log lines every 4 ms,
  and H.264 IDR detection skips zero runs with memchr.
- Remote Play console cards truncate long status text before the Stream button; header session badge
  and controller pill no longer overlap; error hint no longer overlaps footer hints.

## [0.1.8] - 2026-12-15

### Fixed

- Legacy webOS 4 Remote Play with Video quality set to 1080p showed a connected stream with
  no image on NDL v1. Remote Play is now capped at 720p/30 (device info, SDP and decoder
  hint) on webOS 4 regardless of the cloud video-quality setting; 720p was verified to
  render video on the 55SM8600. Cloud streaming keeps honoring the selected quality.

## [0.1.7] - 2026-12-15

### Fixed

- Remote Play across networks/NATs (different house, 4G/5G): configure public STUN servers
  so libdatachannel gathers server-reflexive candidates instead of host-only candidates.
  Host-only candidates cannot be reached by a console outside the TV's LAN, which caused
  `Peer connection: Failed`. Local ICE candidate posts now also use each candidate's real
  `sdpMid`/`sdpMLineIndex`.

## [0.1.6] - 2026-12-15

### Added

- Compact `Local endpoints` / `Remote endpoints` ICE summaries in the log (address:port/type,
  including expanded Teredo candidates) so a photograph shows whether TV and console share a
  reachable network path. Error screen shows 8 log lines and keeps the message to 2 lines.

## [0.1.5] - 2026-12-15

### Added

- Session menu has a **Session logs On/Off** toggle; when on, a live 9-line log overlay is
  shown over the stream (persisted in `conf/settings.json`). Remote Play/ICE logging now
  includes SDP answer size, local/remote ICE candidates, `/ice` POST status and named peer
  connection states (New/Connecting/Connected/Disconnected/Failed/Closed).

## [0.1.4] - 2026-12-15

### Added

- Settings now shows the installed app version in the top-right corner (embedded at build time
  from the build version / `VERSION`).
- Remote Play (xHome) now expands Teredo IPv6 console ICE candidates into host candidates as
  the reference clients do; without this, consoles that only advertise Teredo relay candidates
  never establish media (black screen -> connection lost).

## [0.1.3] - 2026-12-15

### Added

- On-screen session log while connecting Remote Play (and on Remote Play errors): the last
  10 log lines (timestamp, level, tag, message) are shown on the TV so connection failures
  can be read/photographed without SSH. Remote Play start logs `/play` request/status and
  session state changes.

## [0.1.2] - 2026-12-15

### Fixed

- Legacy webOS 4 DualSense/DualShock controllers: kernel 4.4 has no hid-playstation, so HID usages
  arrive shifted through hid-input (Square was the first gamepad button). Detect that layout
  (BTN_C capability on a PlayStation pad) and remap it so Cross selects, Circle goes back,
  Square/Triangle map to X/Y, L1/R1 map to LB/RB, and right stick/triggers use the correct axes.
- Remote Play now fetches session `/configuration` like cloud sessions (keepalive interval) and
  uses generic session status wording.

## [0.1.1] - 2026-12-15

### Added

- PlayStation/DualSense menu prompts: when a PS4/PS5 controller is the active input,
  footer hints show PlayStation Cross/Circle/Square/Triangle glyphs (Cross = Select,
  Circle = Back) and L1/R1 for paging instead of Xbox A/B/LB/RB labels. Prompts follow
  the controller-layout swap setting and switch back to remote/A-B hints on remote input.

## [0.1.0] - 2026-12-15

### Added

- Native C++17 client for LG webOS (no Chromium): hardware NDL video/audio, WebRTC via
  libdatachannel, Opus decode, cloud catalog/search/filters/badges, Remote Play console
  list, settings persistence, lazy artwork loading and Performance HUD.
- Session overlay: in-game menu can open Home and Settings while the stream stays alive
  in the background; Home shows a session indicator and Back resumes the game (video and
  audio pause, input goes neutral, video resynchronises on the next keyframe).
- Legacy webOS 4 controller manager: lists paired Bluetooth gamepads, scans/pairs new
  controllers, connects/disconnects them, and unpairs with confirmation via
  `com.webos.service.bluetooth2`; Bluetooth operations do not stop a background session.
- Controller-first and Magic Remote input: raw evdev gamepads (up to 4 for local co-op),
  hotplug, PS4/PS5 to Xbox button mapping, controller layout/deadzone settings, remote
  fallback gamepad, and identical D-pad/left-stick menu navigation.
- UI localization: English (default), Dutch, Turkish, French, German, Spanish, Italian,
  Portuguese, Polish and Russian, selectable from settings or the TV locale.
- Procedural visuals and accessibility: generated cover/card placeholders, WCAG contrast
  tokens, visible focus rings and consistent rounded cards.
- Branding: "Open Stream" mark (an open ring with a play triangle exiting the opening),
  Signal Lime `#7CF25A` on Ink `#0B1115`, new app icons, platform-neutral splash and brand
  master files under `brand/` shared by webOS, Tizen and future platforms, with
  cross-platform application rules in `brand/PLATFORMS.md`. Identity is explicitly an
  independent hobby/community project (not part of or affiliated with Xbox/Microsoft,
  LG/webOS or Samsung/Tizen), focused on native performance on all TVs/devices and
  keeping older hardware usable.
- Contributor/agent setup: `AGENTS.md` with repository-specific agent instructions and
  best practices, refreshed GitHub PR template, GitLab MR templates (default + release),
  and `.gitattributes` for consistent line endings/binary assets.
- Repository and release preparation: OpenXCloud identity
  (`io.github.batjeciftci.openxcloud`), Homebrew manifest, README, CONTRIBUTING,
  CODE_OF_CONDUCT, SECURITY, SemVer policy, project-name notes, hexagonal target
  architecture docs, issue/PR templates and CI/release workflow skeletons.

### Fixed

- Search/Settings crash: `i18n::set_language` now stores only static language codes
  instead of a dangling temporary string pointer.
- Remote Play controller input: ghost gamepad slots (power-off/duplicate nodes) are
  filtered and the first physical pad is always exported as gamepad 0.
- Fresh-install token persistence: the IPK ships `conf/` as `root:jailer 1770` so the
  app can write `tokens.json` without manual permission fixes.
- Bluetooth discovery accepts HID gamepads by `classOfDevice` as well as device name and
  uses the correct webOS bluetooth2 field names.
- Release tooling and docs: Homebrew repository manifest uses the webosbrew `packages[]`
  schema, derives `ipkUrl` from the IPK version and fills `iconUri`/`sourceUrl`;
  CI/release workflows read the root `VERSION`; stale prototype identity and removed-path
  references cleaned from the source docs.

### Security

- Private vulnerability reporting and token-storage expectations are documented in
  `SECURITY.md`; local/private notes and artifacts stay in the gitignored `.local/`.
