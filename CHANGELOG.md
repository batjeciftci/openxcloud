# Changelog

All notable changes to this project are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project
adopts [Semantic Versioning](https://semver.org/) from the first public release
(see [`SEMVER.md`](docs/SEMVER.md)). The first public pre-release is `0.1.0`;
`1.0.0` remains the first stable release once the legacy webOS 4 TV is verified.

## [Unreleased]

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
