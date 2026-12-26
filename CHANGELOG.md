# Changelog

All notable changes to this project are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project
adopts [Semantic Versioning](https://semver.org/) from the first public release
(see [`SEMVER.md`](docs/SEMVER.md)). The first public pre-release is `0.1.0`;
`1.0.0` remains the first stable release once the legacy webOS 4 TV is verified.

## [Unreleased]

### Added

- 1:1 Xbox TV (XDS) UI parity across Home, Top Header, Guide, Profile, Library, Search,
  Remote Play, Game Detail, "Let's get ready" pre-flight modal, Cloud/Remote Play launch,
  Settings, Sign-In, Controllers, and Error screens: pure `#000000` OLED stage, pure white
  Arched Cloud X Guide mark, 5 square recent tiles plus 6th "Recently played" 2x2 collage
  tile, clean monochrome card stickers, wide 724x407 lower shelf, translucent Library tabs
  and dedicated Search view, D-pad focusable "Connect a console" card, live focusable
  header and PEGI/ESRB glass card on Game Detail, full-width Profile Online status bar,
  r=32 dialogs with footer hint bars and extra chrome removed, and 9-language i18n coverage.
- Real Xbox Live recency and total playtime enrichment from title history and userstats,
  persisted rich game metadata and recency in the warm-start cache, lazy Home recency
  refresh, and polish fixes: masked preview friends, trimmed trailing colons in friend
  presence text, `{n} unlocked` achievements with no totals/score, singular `1 Console`,
  and a clean Game Detail metadata block with no stray caption.
- Unified Home and in-stream Guide with `Home`/`Session`, `Achievements`, and `Friends` tabs
  powered lazily by Xbox Live social data (`SocialPort` / `XboxSocialClient`), using a 60s
  in-memory TTL cache per tab, zero gameplay polling, and calm unavailable/empty states.
- Reordered in-stream Guide `Session` tab with OLED running-game card, live remaining cloud
  playtime countdown badge, cached achievement progress mini-bar, and prominent `End session`
  action near the top.
- Playtime displays via pure C++17 `core/application/time_format.hpp`: relative last-played
  labels on Home Jump back in and Game Detail, lazy per-title total playtime on Game Detail,
  and remaining cloud playtime countdown inside the in-stream Guide.
- Update Available dialog now renders a scannable zero-texture QR code with short release URL
  (kept visible on browser launch failure), opens LG Homebrew Channel first with automatic
  browser fallback on webOS, and shows a `.wgt` PC-install hint on Samsung Tizen.
- Trademark-safe OLED subscription badges (`GAME PASS`, `EA PLAY`, `UBISOFT+`) with 3px accent
  bars across Home, Library, Guide, and Game Detail (zero extra GPU textures).
- Library chronological recency pills (`Today`, `Past week`, `Past month`, `Older`) under the
  `Recently played` filter, clearer `Owned (BYOG)` filter chip, empty-query search discovery
  strip (`Popular & recently played`), and a 3-step Remote Play onboarding card with `Refresh`.
- Accessibility settings (`High contrast` and `Text size`: `Normal` / `Large`) persisted in
  `settings.json` with stronger borders, muted text contrast, bright `#FFFFFF` focus rings,
  and full 9-language UI translations (`nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`).
- Samsung Tizen 5.5+ WebAssembly (`.wgt`) support on the shared C++17 core, UI and WebRTC
  stack: EMSS hardware media sink, Tizen remote and Gamepad API input, Tizen 6.5+ Game Mode
  metadata, IDBFS `/conf` storage, unified containerized build/E2E/install helpers
  (`tools/build-tizen.sh`, `tools/e2e-tizen.sh`, `tools/containers.sh`), cached GitHub Actions
  CI and Release `.wgt` artifacts, and `prepare-release.sh` syncing `tizen/app/config.xml`.
  Verified via containerized build and headless Chromium WASM E2E for Tizen 5.5 and 6.5;
  physical Samsung TV hardware validation remains pending.
- Tizen HTTP transport now dispatches to native libcurl over `tizentvwasm` POSIX sockets on
  real Samsung TVs (avoiding CORS blocks on OAuth and update redirects), falls back to a
  debug-only binary-safe JS fetch proxy in headless Chromium E2E (`--live-auth`, `--tour`,
  `--from-beanjar`), and fails cleanly when native sockets are absent in release mode.
  Added `<access origin="*" subdomains="true"/>` to `tizen/app/config.xml` and enabled
  `-s DISABLE_EXCEPTION_CATCHING=0` on `XC_TARGET_TIZEN`.

### Changed

- 1:1 Xbox Bayside/Edgewater visual parity polish: exact play.xbox.com 1920x1080 coordinates,
  tokens, and copy across all screens on pure OLED `#000000`: soft-glow white focus rings
  (`r+4` outer halo), frameless UI without extra bottom hint bars, 65px header buttons with
  32px icons/avatar and dynamic Guide friend-count pill, edge-to-edge 280x280 cards with
  unfocused bottom gradient + clean badge and focused title + "Played X ago" reveal, Game
  Detail with top header, 2-line 96px H1, capsule badges, and 458x95 Play CTA, full-bleed
  logo-free Cloud Launch hero screen, floating 520px r=32 Guide drawer, and full-screen
  two-pane 456px Settings layout with emerald toggles and sliders.
- Replaced the brand mark with the Arched Cloud X mark across brand masters (including new
  white mark master), webOS and Tizen release icons/logos, splash screen, and preview-ribbon
  assets.
- Removed the static OS launch splash on webOS (`noSplashOnLaunch: true`,
  `spinnerOnLaunch: false`, `bgColor: "#000000"`, unused `splash.png` assets deleted) and
  Tizen (pure `#000000` `#xc-boot` curtain without a static SVG mark) so launch goes directly
  into the animated opening screen.
- Native `Screen::BootIntro` opening animation (`3.40s`, always plays on launch regardless of
  UI animations setting or platform tier, with a `400ms` input-skip grace period so
  launch-button bounce cannot dismiss it before Frame 1): fills the Arched Cloud X from white
  to Signal Lime on release builds, or with a leading Preview Blue wave crest transitioning to
  Signal Lime plus an inline `PREVIEW` pill on preview builds, running in parallel with
  background auth and cache loading.
- Pure C++17 procedural startup sound (`core/application/boot_chime.hpp`, Final C "Cloud Sax +
  Spark Dissolve") synthesized off the UI thread and played via a one-shot webOS SDL2 audio
  adapter (closing `SDL_INIT_AUDIO` on completion, skip, exit, background, or before any
  stream starts) and an ES5-safe Tizen Web Audio API bridge, controlled by a persisted
  `Startup sound` setting (default On) with translations across all 9 non-English languages.
- Switched brand masters, splash, webOS `iconColor`, Tizen boot background, and shared SDL
  UI stage/base/scrim tokens to pitch-black OLED (`#000000`) with elevated dark panels, and
  added a vertical cloud-fill loader on the shared busy screen.

## [0.4.2] - 2026-12-25

### Fixed

- Xbox sign-in no longer gets stuck on "Couldn't load your profile": accounts outside supported
  Xbox Cloud Gaming regions now sign in with Remote Play only, failed sign-in no longer saves a
  broken token file, startup errors explain the actual account or connection problem instead of
  a generic message, and the error screen offers Sign out to recover a saved session.

## [0.4.1] - 2026-12-25

### Changed

- Controller input pacing rewrite: even-span DualSense stick axes are centered and trigger
  rest/flat mapping corrected, healthy evdev rediscovery no longer rescans continuously, analog
  reports coalesce while discrete edges stay ordered, and unacknowledged reports retry with a
  bounded count so idle controllers do not flood the input channel.
- Low-latency media pipeline: RTP recovery uses fixed sequence-indexed rings with shorter
  adaptive NACK waits, tighter video/audio queue caps, a faster H.264 access-unit scan and an
  NDL audio fast path, and the webOS build compiles the app and ARMv7 third-party libraries
  (`libopus`, `libdatachannel`) at `-O2` instead of `-O1`/`MinSizeRel`.
- Main-loop and UI performance: SDL wake events coalesce, idle shell screens no longer wake on a
  fixed controller timer, text measurement cache growth is bounded, Luna calls avoid shell
  interpolation, browser launch runs off the UI thread, auth device-code polling releases its
  lock during waits, and the Session log overlay skips translation lookup on raw lines.

### Fixed

- Network setup no longer races the first ICE candidate wakeup against the SDP offer wait (which
  could stall negotiation for 6 seconds), and the input loop only clears backpressure retry
  scheduling when the active input channel is actually drained.
- Bluetooth2 controller pairing reads multiple Luna subscription responses so `endPairing` is
  received, and child `luna-send` processes close their redirected descriptors cleanly.

## [0.4.0] - 2026-12-23

### Added

- Legacy webOS 3.5+ support on the NDL v1 (`ndl-webos4`) 720p30 path: release probing keeps
  a host-tested `/etc/starfish-release` fallback when `/var/run/nyx/os_info.json` is absent
  (the webOS app jail exposes `os_info.json` at runtime), packaging preserves the `conf/`
  group 5000 on webOS 3.x opkg/libbb extraction, and the guest E2E relay runs without the
  guest Python `json` module. In-app Bluetooth2 pairing is gated to webOS 4.x; the webOS 3.x
  Controllers screen is read-only and points to TV Bluetooth settings. webOS 3.9.3 is
  container-verified in Beanjar for deterministic scenarios, diagnostics and a live cloud
  stream with NDL v1 video/audio; real-TV verification and webOS 3.5 hardware remain pending,
  and 2017 `m16p` direct NDL audio stays disabled by SS4S.
- Warm start from a versioned, bounded, atomic private snapshot (`conf/cache/startup.json`
  plus a separate avatar file) of the profile, catalog and linked consoles. When a sign-in
  session is present Home is published from that snapshot without waiting for profile,
  catalog, console, avatar or artwork network calls, then refreshed in the background while a
  non-intrusive "Refreshing Home..." state is shown. Rejected sign-in or sign-out clears the
  snapshot and returns to sign-in; transient network errors keep cached Home usable with an
  error toast and automatic retry. Preview builds still substitute placeholder profile and
  console text.
- Automated Preview channel with a Git Flow-lite branch model: feature and fix PRs target
  the `preview` branch, which publishes the side-by-side `OpenXCloud Preview` app with a
  CI-only numeric version and a rolling GitHub prerelease containing the IPK, preview
  description and preview-only Homebrew manifest. `main` stays stable; promotion is
  `preview` -> `main`, and releases remain `vX.Y.Z` tags on `main`. Repository `VERSION`,
  release `appinfo.json` and release Homebrew manifests are never changed by preview builds.
  Testers add
  `https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json` as a second
  Homebrew custom repo and receive updates through Homebrew.
- Preview builds now apply the diagonal PREVIEW ribbon to the in-app logo and webOS launch
  splash in addition to both app icons, and the preview channel manifest and description use
  the ribbon icon. The in-app brand mark stays monochrome white so the ribbon is its only
  colour; release branding assets and manifests stay unchanged.
- Scriptable deterministic E2E tooling: `tools/xc-diag` scenarios gained immediate
  `expect` state assertions (`eq/ne/gt/ge/lt/le/exists` on dotted paths), `log_contains` and
  `log_absent` log-ring assertions, and offline `--validate`/`--dry-run` scenario checks.
  `tools/e2e-beanjar.sh` plus `tools/e2e_beanjar.py` boot/reuse the Beanjar preview VM,
  enable `conf/debug` only inside the shipped `conf/`, relay the guest diagnostics socket over
  a persistent local Unix relay, run deterministic scenarios (`app-sweep.json` included), and
  collect state/logs/screenshots under `.local/e2e/<run>/`; `--fast` reuses a warm VM and
  installed app without rebooting or rebuilding. Scenario actions pace/retry the 120 ms rate
  limit, log assertions baseline at scenario start, lease-busy failures do not disturb another
  worker, and IPK installs verify preview-only package metadata before any VM call. Scenario
  `--no-screenshots`/`--assert-only` skips screenshot capture/transfer while keeping
  state/log assertions and failure evidence; `--fast` and `smoke`/`--smoke` use it by default
  and `--screenshots` opts back into full evidence. The guest relay works with Python 2.7
  (webOS 4) and Python 3, uses a unique per-run host socket directory, retries transient
  screenshot timeouts, rejects traversal and link tar members, and `tools/containers.sh tv up`
  recovers a stopped `tv1` in a running
  container. Live streaming scenarios are opt-in and matchmaking/game UI remains external.

### Changed

- Logging and debug diagnostics recording no longer block gameplay: log lines, sanitized
  diagnostics records and SS4S/NDL output messages are written on bounded background queues,
  with overflow dropping debug/info/oldest entries instead of stalling input, media or UI
  threads, and repeated per-event/button/feed logs removed or rate-limited. The on-screen log
  overlay still reads recent lines from the in-memory ring.
- Controller input defaults now match the official web client: Controller deadzone defaults to
  Off (raw stick axes, optional 4/8/15% radial deadzone remains selectable and persisted
  nonzero values still load), evdev stick normalization follows Chromium joydev
  center/flat slope math (kernel `flat` threaded from EVIOCGABS), trigger values pass the
  joydev-corrected axis through Chromium AxisToButton without a custom release zone, and both
  V2 and legacy physicality use the official stick-hypot threshold with an idle settle frame
  that clears only the stick physicality bits while preserving axes and transition counters
  (legacy v1 has no physicality field and skips idle settle). V2 acknowledgements follow the
  official frame-id floor, retiring pending frames through the acknowledged id or the whole
  queue for a newer unknown id.
- RTP recovery, RTCP reception, depacketization, H.264 access-unit inspection, statistics and
  NDL/SS4S feeding now run on bounded off-receive workers instead of the DTLS/SCTP receive
  callback, so slow recovery sends, sink feeds, Opus decode or frame inspection cannot stall
  incoming RTP, RTCP, data-channel acknowledgements or input. The receive callback only
  enqueues bounded raw RTP/RTCP for the video RTP pipeline worker (`RtpRecovery ->
  RtcpReceivingSession -> H.264 depacketizer`) and raw audio RTP for a dedicated audio media
  worker, while a separate video media worker handles video inspection/feed and keyframe
  state; audio backlog cannot starve video and media worker queue/inspection/decode work is
  isolated. Because bundled SS4S/NDL only has per-stream feed guards and cross-stream
  feed/reload concurrency is not proven safe, the sink serializes its stateful SS4S player and
  NDL calls (video/audio open/close/fallback, audio reset, SetArea, buffer query and both
  feeds) behind one hardware mutex; static module-name lookup and the UI diagnostics buffer
  query remain outside the lock. Receive-thread packet timestamps are carried through worker
  batches so recovery gap/jitter metrics and observed-gap waits use arrival time rather than
  worker batch time.
  Queues are bounded to 16 video frames/4 MiB and
  64 audio packets/256 KiB; video overflow clears queued video, drops delta frames until a
  keyframe and requests one keyframe once per overflow/oversize resync generation on the
  background thread (rate-limited/deferred first attempts keep the background retry), while
  audio overflow drops oldest packets. Pause clears both queues and the raw receive queue,
  resets recovery ordering and the depacketizer partial access unit, and advances the shared
  sink feed epoch. Video overflow resync is generation-scoped
  so an older in-flight keyframe may feed but cannot clear a newer overflow's keyframe wait or
  trigger a duplicate request. Cumulative overflow/oversize, audio-drop, resync-dropped,
  sent resync-keyframe-request and resync-generation-attempt counters are exposed in stream
  stats, the periodic debug stats line and diagnostics state while the drop log stays
  rate-limited.
  Background/pause clears queued media and advances the monotonic pause epoch without
  waiting for an in-flight sink feed; the worker passes the item epoch to both video and
  audio sink feeds and the sink rejects stale pre-pause feeds (including an IDR before it can
  clear resume `await_keyframe`, and Opus PCM callback blocks after decode), while the sink
  background gate stops an in-flight feed. Pending sink keyframe needs are left untouched
  while paused and consumed once by the resume transition, which arms a single coalesced
  post-resume keyframe request; the background loop paused clear, resume consume/arm and
  background pending snapshot are serialized with resync/oversize request admission and
  retry-state updates under the pause lock, with pause-generation checks and an arm-time
  sent sequence so stale or preempted items cannot duplicate the resume request, a
  successfully sent immediate request clears pending resume retry state while
  rate-limited/deferred requests keep their retry, and resync-dropped frames drain sink
  needs without duplicate retries. Stop joins the video/audio media workers and RTP pipeline
  worker before closing the peer connection, waiting for at most one in-flight sink
  feed/packet per worker. Video/audio frame counters count only sink-accepted feeds (resync-dropped
  deltas and stale-epoch rejections are excluded and logged rate-limited), and on-frame
  timings now measure media-worker processing instead of the receive callback; feed timings
  measure the serialized SS4S calls and exclude hardware-lock wait. Controller deadzone and
  input value behavior are unchanged.
- Controller event discovery now runs on a separate inotify-driven thread that opens and
  initializes pads before handing them to the input thread, retries transient node/probe
  failures with bounded backoff, reconciles claimed pads after inotify overflow, and falls
  back to periodic discovery or a self-pipe wake when those facilities are unavailable, so
  hotplug scans and capability probing never block gameplay input; the input thread blocks in
  poll without periodic resync timers and reconciles state only on open, device
  removal/errors or SYN_DROPPED (with a bounded deadline if no SYN_REPORT follows).
- Video recovery now adds missing explicit `a=ssrc:<rtx>` lines from remote SDP
  `a=ssrc-group:FID` pairs per media section before `setRemoteDescription`, so libdatachannel
  routes incoming RTX packets to the video track; RTP recovery retries NACKs up to a bounded
  10 attempts and on watchdog expiry skips all expired missing sequences while keeping later
  buffered packets and ordering instead of clearing them. Full receiver jitter/playout
  buffering and A/V sync remain follow-up work.
- Startup no longer blocks first Home on the gamerpic download or on an 18-title Store
  metadata prefetch. Profile refresh, catalog, consoles and avatar requests run concurrently
  where safe; catalog scopes are fetched in parallel; MSA, Xbox user, XSTS and cloud/xHome
  provisioning calls are reused instead of repeated; and Store metadata/artwork loads lazily
  for visible and near-visible tiles, with cached metadata loading and saving moved off the
  main thread. Startup phase timings are logged.
- Documentation, READMEs, PR/MR templates and repository guides were condensed to plain
  reference material. Microsoft/Xbox account authentication is described only as a required
  service flow, not as a feature or selling point.
- Automatic update checks are now always enabled in both release and preview builds and cannot
  be disabled: the Automatic update check setting row was removed and legacy
  `auto_update_check` settings are ignored. Release builds check the fixed release manifest and
  package id; preview builds check the fixed preview-channel manifest and preview id. Checks
  run at most once per app session after Home is idle with no active streaming/PiP session,
  busy screen, overlay or dialog, stay notify-only with a toast once per available version,
  and never download or install. Manual Check for updates checks the same channel manifest.
- Auto bitrate now uses conservative native bandwidth feedback. Auto uses the Xbox profile
  ceilings: 1080p60 up to 21 Mbit/s (Wi-Fi starts at 12 Mbit/s), opt-in 1440p up to 30 Mbit/s
  (Wi-Fi starts at 15 Mbit/s), and legacy 720p30 15 Mbit/s Ethernet/unknown or 12 Mbit/s
  Wi-Fi. Active 1 s windows cut the cap 10% on sustained loss (>= 4 lost packets and >= 2% of
  packets) and 15% on delivery gaps (> 100 ms max or > 40 ms p95), never below a 4 Mbit/s floor
  (6 Mbit/s on 1080p60/1440p), and three clean windows ramp 10% (minimum 250 kbit/s) back
  toward the ceiling. Explicit user caps, including the added 3, 2 and 1 Mbit/s caps, are a
  hard maximum: feedback may lower below them but never above, and the floor is clamped to the
  cap so low manual caps are never lifted. The service still decides the actual bitrate.
- Streaming debug logging now emits a compact 1 s stats line while media is active, independent
  of shell overlays and skipped while paused/backgrounded: stream fps/bitrate, input sender
  sample-to-send delay, ack RTT, retransmits, frames sent/acked, queued/backpressure/stale-drop
  counters and pending age, RTP recovery
  hold durations with recovery/wait-expiry/NACK-exhausted/memory-bound/overdue reasons, current
  RTP window max/p95 gap, jitter and loss, plus debug-gated timings for full video/audio
  onFrame callbacks, H.264 access-unit inspection, NDL audio-buffer queries and SS4S video/audio
  feed calls with duration and slow-call counts. The existing detailed debug stats log includes
  the same feed timing fields.
- Input now negotiates Xbox's V2 transport (`unreliableinput` + `reliableinput` 2.0) by
  default when Local co-op is off, sending transition-counted frames immediately on an
  unordered, zero-retransmit channel with server frame acknowledgements (immediate changed
  frames, unchanged newest frame retried at 16 ms). Input sends have no byte-size bufferedAmount
  threshold: any existing libdatachannel queued backlog (`bufferedAmount > 0`) defers new
  messages, V2 preserves every button/trigger/mask edge while coalescing stale intermediate
  analog stick states and cumulative transition counters, legacy ordered input trims stale
  history only under sustained backpressure, and recovery sends current/recent state once.
  Closed sends keep the closed-channel retry; bytes already accepted by usrsctp but
  unacknowledged remain invisible to the client, which is documented with queued/backpressure/
  stale-drop stream stats, debug logs and rate-limited warnings. The unordered V2 channel
  avoids ordered SCTP head-of-line stalls and stale input queuing under packet loss. All active
  physical controllers aggregate deterministically into V2 wire slot 0 (buttons OR, triggers
  max, sticks sum clamped, releases recomputed; a sole pad at any local slot maps to slot 0),
  and two or more pads show a shared-Player-1 notice explaining how to enable Local co-op.
  Settings adds a persisted Local co-op toggle (default Off): On selects the ordered legacy
  channel for per-controller slots, and changing it during a session shows a restart notice
  without renegotiating the active stream. If Local co-op is requested but the service offers
  only V2, both logs and diagnostics distinguish requested vs effective mode and a localized
  notice explains that legacy input is unavailable so controllers share Player 1. Legacy v1
  input remains ordered, change-driven per-pad snapshots with bounded history as a fallback
  when V2 is not offered.
- Controller input now flows through one normalized router into the transport: evdev
  calibration selects stick/trigger roles from static kernel axis capabilities/range signs and
  the device layout hint (including Bluetooth Xbox/Android, webOS 4 generic HID and
  hid-playstation layouts), applies trigger release deadzone and user deadzone/layout once,
  recovers cached state after `SYN_DROPPED` or quiet input stalls, surfaces broken device
  handles as disconnects, emits per-frame edges for fast press/release, bounds and coalesces
  queued input, and avoids periodic rescan/resync stalls on the active input path. Menus, PiP
  and paused states forward neutral snapshots while retaining live controller state, which
  resumes immediately on return to gameplay; held buttons no longer wait for another
  controller event to take effect.
- The media sink no longer polls SS4S/NDL video latency or reopens the hardware decoder when
  reported queue lag stays high, matching the official browser client; the Performance HUD
  drops the module-reported video lag field.
- Preview builds show a fixed bottom-left `PREVIEW <label>` watermark on every screen, including
  streaming overlays, and default to the next patch after repository `VERSION` (`0.3.1` ->
  `0.3.2`) instead of incrementing patch numbers on every local build. The IPK filename and
  watermark append a UTC `-preview-YYYYMMDD-HHMMSS` suffix for uniqueness while numeric
  appinfo/package metadata keeps the target version; release builds are unchanged.
- RTP recovery waits at most 180 ms for missing packets instead of 300 ms on high-latency or
  lossy links.
- Settings adds an opt-in 1440p video quality on modern webOS that uses the modern Microsoft web
  profile and resolution-update handshake, falls back to 1080p when the decoder or service
  rejects it, and reports requested versus delivered resolution in the Performance HUD.
- Connection robustness: API response bodies are capped at 4 MiB, RTP loss recovery retries
  NACKs and requests a keyframe even when media goes silent, late local ICE candidates are
  reposted within a bounded retry window, and queued controller snapshots preserve button edges
  under backlog.

### Fixed

- Controller hotplug discovery now recovers when `/dev/input/eventN` nodes are pre-created and
  attaching or detaching a pad leaves node stat identity unchanged with no inotify events:
  discovery keeps a bounded slow backstop while slots are free, resets exhausted probe retries
  and revalidates rejected non-gamepad nodes after a short TTL on the discovery thread, treats
  empty-name/probe/open failures as transient, and forgets rejected state on inotify node
  events, while gameplay input remains fully event-driven and pad discovery still assigns the
  lowest free slot.
- Background shell work now pauses while a cloud/Remote Play session or PiP is active:
  startup refresh and avatar downloads, art metadata/image fetches, cache writes/pruning and
  art decoding stop or are cancelled, pending art queues are cleared and stale decoded results
  are dropped. Nonessential refresh resumes after the session is fully inactive and a shell
  screen is visible again; manual Check for updates is refused during an active session, and
  the session DELETE request runs on a tracked teardown worker that is quiesced before the next
  session instead of a detached thread that could overlap gameplay, and queued deletes drain at
  shutdown without blocking the UI thread.
- Quitting from the in-stream menu now closes the app immediately instead of leaving the
  stream dormant and the app unresponsive. A quit confirmed by controller, remote, pointer or
  virtual input is checked before the main loop waits and after input and frame processing,
  so the app never enters a blocking stream wait before shutdown.
- Legacy/co-op ordered input is now event-driven: changed per-pad snapshots (up to four
  physical slots) drain in arrival order immediately without 40/50 ms edge dwell, release
  priority, 8 ms analog cadence or 500 ms heartbeat timers. Same-edge analog updates coalesce
  to the newest snapshot and history stays bounded at 64 snapshots; short backpressure keeps
  every queued edge, sustained backpressure (>=100 ms) trims stale history older than the recent
  100 ms window while preserving recent edges and the newest state, and recovery sends only
  those recent edges/newest state once. A closed-channel send failure retries the pending
  ordered edge at the existing closed interval without replaying stale state.
- Gameplay controller input keeps V2 on the plain changed-frame path: every changed edge
  updates the cumulative transition counters/state and sends immediately on the next input
  tick while the channel is not backpressured, the unchanged newest unacknowledged frame
  retries every 16 ms until acknowledged or replaced, and any libdatachannel queued backlog
  (`bufferedAmount > 0`, no byte-size threshold) defers new messages. During backpressure V2
  preserves every button, trigger press/release and pad-mask edge in order, coalesces only
  stale intermediate analog stick states into the newest edge state, and recovers with
  cumulative transition counters and the latest state; libdatachannel-queued sends are counted
  and reported through stream stats/debug logs and rate-limited backpressure/stale-drop
  warnings. Residual: bytes already accepted by usrsctp but unacknowledged are not visible to
  libdatachannel, so ack-silent service sessions still rely on the unordered zero-retransmit
  channel and this coalescing. Release-only timers and multi-stage retry backoff are removed so
  rapid L1/LB presses and camera releases are delivered without artificial delays or collapsed
  edges; legacy/co-op snapshots use the same immediate ordered path, and periodic controller
  scans no longer reopen unchanged non-gamepad input devices while rescanning recreated nodes.
- Gameplay streaming no longer runs shell housekeeping on the main loop. The shell sleeps
  while a session is active and closed (no draw/SDL present, no toast/log/HUD/art/update/
  catalog locks or copies) and wakes only for explicit events: a Guide/Home 650 ms long hold,
  TV remote Exit/menu, stream ended/failed, idle warning or visible overlay deadlines.
  Stream keyframe requests are serviced on the transport media path. Gameplay and shell
  controller input use separate routers and locks: live gameplay
  goes straight to the stream sink without shell UI actions or neutral snapshots, shell open
  neutralizes input once, and closing resumes the current physical pad state immediately.
  The shell controller wake is signal-first and bounded to 8 ms while shell input is active
  (without polling during gameplay, background or idle streaming), and pointer motion only
  redraws when the hover hit target, pointer visibility or active state changes.
- V2 input on a service that sends no ack feedback keeps retrying the newest unacknowledged
  frame every 16 ms, and the unacknowledged-frame warning is logged once when no ack feedback
  exists while malformed, mismatched or previously-working acks keep reporting every 2 seconds.
  New button, trigger and stick changes send immediately with cumulative transition counters,
  and the pending frame history stays bounded.
- Controller D-pad and button navigation on Guide, Settings and other menus now wakes the
  UI thread directly instead of relying only on SDL's cross-thread Wayland wakeup roundtrip,
  so rapid presses keep every edge, render individually and land in order instead of pausing
  and jumping. Queued controller actions drain without an artificial wait, streaming
  housekeeping and stream-failure checks run at frame cadence instead of a 4 ms spin, and
  pending virtual remote releases keep their 150 ms hold deadline.
- Shell screens, Guide/Profile overlays, confirm/update dialogs, toasts and PiP now repaint
  only when visible state changes or an animation is active (spinners, sign-in countdown,
  stream HUD/log refresh, toast expiry); input still wakes the main loop immediately and idle
  polling drops to 10 Hz. Rounded rectangles, pills and cards now use cached corner masks with
  solid fills instead of allocating and uploading a full-size coverage texture per shape size,
  removing Guide-open and focus-change texture stalls while preserving anti-aliasing and exact
  720p/1080p preview output.
- Xbox 360/XInput receivers handled by xpad now map `BTN_NORTH`/`BTN_WEST`
  (`BTN_X`/`BTN_Y`) to X/Y instead of the positional PlayStation/Nintendo order; the layout is
  selected from evdev capabilities and axis ranges, so hid-generic pads and PlayStation
  controllers keep their existing mappings.
- Generic hid-input gamepads now use Linux's sequential button order (`BTN_NORTH`/`BTN_WEST`
  as X/Y) instead of positional Xbox codes, and ambiguous all-unipolar axis layouts are
  resolved from the initial neutral snapshot at open (right stick on `ABS_Z`/`ABS_RZ`, triggers
  on `ABS_RX`/`ABS_RY` when centred/low respectively). This fixes swapped X/Y and stuck
  right-stick/phantom-trigger input on generic Bluetooth/Android gamepads without
  controller-specific name rules; positional drivers and legacy PlayStation HID keep their
  existing mappings.
- Bluetooth Xbox Wireless and Elite controllers now use their Android-style evdev layout
  (right stick `ABS_Z`/`ABS_RZ`, triggers `ABS_BRAKE`/`ABS_GAS`, no `ABS_RX`/`ABS_RY`) instead
  of sending the centered right-stick axes as half-pressed LT/RT, fixing Xbox Home jumping and
  restoring right-stick/trigger control.
- Streaming teardown and cancellation now abort in-flight curl work promptly, remove the blocking session DELETE from the UI path, deliver the initial and resumed REMB cap as soon as media arrives, report a single keyframe request per loss event, keep the first-send RTT for input acknowledgement metrics, avoid reusing V2 frame IDs across channel reconnects, and resume the app/OS background state without stale video-latency reloads. Device behavior still needs real-TV burst/Wi-Fi validation.
- The in-stream Guide menu now repaints only when its state changes and wakes the main loop
  immediately for controller UI actions, removing continuous 4 ms polling and full-overlay
  redraw work during menu navigation.

- Controller input bootstrap now follows the Xbox web/independent-client order: client
  metadata is sent when its input channel opens, controller registration and gameplay reports
  wait until the video sink is actually decoding, and data channels are created in xbox.com
  order so SCTP stream IDs match the web input model. With Local co-op off (default), V2 is
  offered regardless of pad count and reports carry one aggregated logical pad on wire slot 0;
  with Local co-op on, streams select legacy per-controller slots. Legacy input now queues
  every button, trigger, and pad-mask edge so quick menu taps cannot collapse to neutral before
  the next input wake; queued snapshots drain in arrival order with bounded history and
  closed-channel retries preserve the pending edge without stale replay.

- Cloud playability is now conservative: static Game Pass membership no longer marks a title as
  streamable on Xbox Cloud Gaming. Titles require an explicit cloud availability flag or account
  access (entitlement/owned, free-to-play, or recognized account `userPrograms` cloud paths such
  as CALLISTO/F2P/BYOG/FERDINAND); Game Pass-only console titles such as GTA VI now show
  Unavailable in Library, stay out of Home playable shelves, and are blocked by the launch guard
  with "Can't play on Cloud" instead of failing session startup with a NoEntitlement error.
  Duplicate-scope merges preserve genuine access facts without reintroducing the false positive.
- Connected controllers from the TV's Bluetooth settings now appear on the Controllers screen on
  modern TVs, merged with evdev controllers and deduplicated by name; the read-only connected list
  replaces the TV Settings card whenever a controller is connected.

- Remote Play xHome now ends stale sessions when `POST /keepalive` returns 404,
  `SessionNotActive` or `SessionNotFound`, matching cloud-session expiry handling; healthy
  keepalive responses are unaffected.

## [0.3.1] - 2026-12-17

### Fixed

- Gamepad discovery now enumerates `/dev/input/event*` and identifies pads by evdev capabilities
  instead of a name/VID-PID allowlist. This accepts Xbox 360/XInput receivers such as the Manba
  One dongle (`045e:028e`, "Microsoft X-Box 360 pad"), custom-named Bluetooth gamepads, and
  Developer Mode jails where `/sys/class/input` is unavailable; remotes remain excluded by name.

## [0.3.0] - 2026-12-17

### Added

- Settings > Account now has a built-in **Check for updates** action: it compares the installed
  build against the published Homebrew release manifest and shows an up-to-date, update-available
  or error status dialog. When a newer release exists, the dialog can open the fixed release page
  in the TV browser or direct you to update through Homebrew Channel. It never downloads or
  installs updates itself.
- Opt-in **Automatic update check** setting (off by default and persisted backwards-compatibly):
  when enabled, it runs at most once per app session after Home is idle, only when no active
  streaming/PiP session, busy screen, overlay or dialog is present, and never retries
  automatically after a failure. Preview builds disable automatic checks entirely.
- Floating in-app update toast on Home, Library, Consoles and Settings: bottom-center above the
  footer hints, raised rounded icon-and-text card that wraps full messages, shows at most two
  toasts, dedupes by key, auto-dismisses after five seconds, pauses expiry while hidden by any
  modal, overlay, dialog or full-screen screen, avoids the Settings panel and PiP dock, and never
  steals focus or captures input. The manual check always uses the status dialog; the automatic
  check never opens a dialog and only shows the floating toast once per available version. All
  new strings are translated across every supported locale.
- Update checks send no tokens, account data, device IDs or query secrets, use only the fixed
  published Homebrew manifest URL, and construct the release page URL solely from the validated
  version. Remote manifest URLs are never opened.

### Changed

- Account settings now lists Check for updates and Automatic update check ahead of Restore
  defaults and Sign out; existing settings JSON files load with automatic update checking off.
- Legacy LG webOS 4.x operation: the owner reports OpenXCloud works fluently on the legacy LG
  55SM8600PLA TV (webOS 4.10.2); 0.3.0 remains a public pre-release, the formal 1.0.0
  end-to-end feature matrix is still pending, and real-TV verification of the new update
  checker and toast remains pending.

## [0.2.1] - 2026-12-17

### Fixed

- Homebrew Channel now shows the package description from the hosted
  `full_description.html` asset referenced by `fullDescriptionUrl` in `apps.json`;
  release assets include the HTML beside `apps.json` and the manifests.

## [0.2.0] - 2026-12-17

### Changed

- Selecting the console or cloud game that is already active, including while browsing in
  PiP, now resumes the existing session instead of tearing it down and opening another one.
  Switching between Remote Play, consoles or cloud titles stops the old session first
  (transport disconnect, threads joined, backend session deleted best-effort, auth unpinned,
  sink closed) and failed starts roll back any created session instead of leaving a stale handle.
- Rebuilt the TV UI around an Xbox-style dark shell: white monochrome OpenXCloud logo mark,
  centered Home / Consoles / Library icon navigation, controller indicator and profile avatar,
  and a floating Guide sidebar (profile, last played card, navigation rows, real bottom
  actions).
- Home now pairs a full-bleed 16:9 focused-title hero backdrop (portrait covers are never
  upscaled full-bleed) with five larger square art-only "Jump back in" cards, compact
  bottom-left badge and bottom-right controller icon, and a reference-style lower row with one
  double-width primary card plus fixed single cards for consoles or featured cloud titles; page
  counters, under-card labels, subtitles and the Home hint strip are gone.
- Applied one central 1.15x UI scale across typography, icons, spacing, controls, headers and
  floating panels, with symmetric outer margins, equal grid gutters, matching panel padding and
  centered dialogs; Home/Library grids adapt to five columns at 1920x1080 with vertical Library
  scrolling intact. Settings labels, values, slider tracks/readouts, toggle values and help text
  now share fixed columns, wrap in full instead of truncating or shrinking, and include localized
  category labels, with every supported locale rendered by the deterministic host preview.
- Empty Home and Consoles screens always keep a visible D-pad focus target on the header after
  Guide/Profile overlays close, Settings/Pairing returns, catalog rebuilds to empty, and
  confirmation dialogs cancel; empty Consoles Down no longer clears focus, while valid content
  focus is preserved on non-empty screens.
- Replaced the standalone Search screen with inline Library search (field, on-screen keyboard
  overlay, live results and retained query). Library uses the same square art-only Home card
  geometry in a continuous five-column vertical scrolling grid (pinned search/filter header,
  auto-scroll focus, scroll-aware hits and next-row artwork lookahead) with multi-select AND
  facets (Recently played / All games / Game Pass / Cloud gaming / Free to play / Owned) and
  per-facet counts, plus a dedicated Consoles tab between Home and Library and a floating profile
  menu backed by real flows (My consoles, Controllers, Settings, Search, Sign out).
- Added distinct vector console icons (Series X tower, Series S compact, Xbox One family, generic
  fallback) with localized console type labels under names on Home and Consoles cards; unknown
  protocol types use the `Xbox console` fallback. Artwork prefetch keeps bounded thumbnail/hero
  caches with next-row lookahead near Home/Library boundaries, and metadata names rebuild active
  Library results and facet counts without dropping focus.
- Cloud catalog parsing now honors explicit `cloud_playable` flags first and otherwise derives
  availability from cloud-catalog Game Pass program/entitlement, ownership or free-to-play facts;
  duplicate records merge entitlements/playability/programs instead of discarding later scope
  facts. Explicit-negative and unconfirmed titles remain unplayable, are excluded from Home
  shelves, are labelled unavailable in Library, and are blocked from cloud launch with a clear
  message; Game Pass/status badges follow the same truth.
- Settings is now a floating rounded window over dimmed Home with grouped category navigation
  (Audio & video, Streaming, Input, Account), filled selected pills, toggles, sliders, chevrons,
  help text and confirmations; every setting is preserved.
- Restyled Library inline search, Controllers pairing, sign-in, busy/error, stream Guide menu,
  HUD, logs, idle warning and PiP window with the same rounded, borderless component language.
- Gamepad Guide/remote Guide key toggles the Guide overlay on shell screens, L1/R1 cycles the
  header/categories, profile closes from outside click, the Close pill or Back, Sign out opens
  the confirmation from both pointer and keyboard, and missing metadata shows descriptive labels
  instead of raw title IDs.
- Preview builds now show deterministic, non-PII placeholder account text (`Player#1234`,
  `Alex Example`, empty real name, consoles `Living Room`/`Bedroom`/`Studio`) across UI and
  diagnostics while retaining the allowed real avatar photo; preview UI readback screenshots
  keep the placeholder identity unmasked and note `preview placeholder text identity unmasked
  (avatar retained)`. Release builds retain account-chip masking and every screenshot refusal
  unchanged.
- Local preview builds now install side by side with release under app id
  `io.github.batjeciftci.openxcloud.preview` and title `OpenXCloud Preview`, with preview icons
  and IPK `io.github.batjeciftci.openxcloud.preview_<version>_arm.ipk`; preview data stays in
  its own `$HOME/conf` (separate sign-in/settings, no automatic release token copy), Homebrew
  manifests are skipped, and release identity/artifacts stay unchanged.

## [0.1.11] - 2026-12-16

### Added

- **Restart Xbox** in the Remote Play stream menu: stops the current session, reboots the linked
  console after a destructive confirmation, and returns Home with a result dialog.
- Opt-in, local-only diagnostics and semantic UI automation bridge for development and remote QA:
  mode-0600 Unix socket only, started only with `conf/debug` or `XS_DEBUG=1`, bounded sanitized
  logs/state, redacted UI or optional TV composite screenshots, and input actions sent through the
  normal input path with an exclusive lease and rate limit; no telemetry or external connections.
- Host-side `tools/xc-diag` CLI and scenario runner with wait/checkpoint commands; artifacts are
  restricted to `.local/`.
- Capability-first Auto bitrate: capable 1080p60 sessions use up to 20 Mbit/s (Wi-Fi starts at
  15 Mbit/s and ramps on clean links), while legacy 720p30 sessions keep 15 Mbit/s on Ethernet and
  12 Mbit/s on Wi-Fi; explicit user caps stay authoritative.
- Expanded Performance HUD and debug stats showing data-channel ping, bitrate cap and reason,
  delivery gap (max/p95), jitter, loss, receive buffer, keyframe age, queues and module-reported
  video lag, plus a one-time Wi-Fi stall hint.
- Integrated Cloud search on the Cloud tab: the catalog search field opens the on-screen keyboard
  directly and keeps query/results for the session; navigation is now Cloud / Consoles / Settings.
- Confirmation dialogs for quitting from Home and ending/quitting from the stream menu, navigable
  with D-pad, gamepad and Magic Remote pointer; Back resumes an active PiP session.
- Streaming controls in Settings: video codec (Auto / Compatibility / Higher quality), cloud
  region, IPv6 candidate preference and 1080p HQ; H.264 offers include Main profile level 4.2
  with the negotiated profile shown in the Performance HUD.
- Artwork disk cache with bounded budgets (48 MB modern, 20 MB legacy), off-thread decoding and
  LRU UI caches; search and catalog state survive tab/search switches.
- Localized new labels, hints, dialogs and errors for all ten supported languages.
- Preview-build mode for local TV testing: `tools/build-webos.sh --preview <version>` stages the
  PREVIEW icon badge, keeps `appinfo.json`/package versions numeric and puts `-preview` only in
  the local IPK filename; preview builds leave release manifests untouched.
- `tools/render-ui-preview.sh` for deterministic host UI preview rendering from `app/preview/` and
  the SDL UI adapter.

### Changed

- Console UI restyled around neutral ink surfaces, one green accent and visible white focus rings,
  with larger TV-distance typography and responsive 720p/1080p layouts; dialogs and hints use
  clearer active/selected states.
- PiP is now a compact floating bottom-right window; pointer hover works on Magic Remote/mouse
  without stealing focus and clicking PiP resumes the session.
- Video quality defaults to Auto (1080p on webOS 5+, 720p on webOS 4; Remote Play stays 720p on
  webOS 4), joining Auto frame rate and adaptive Auto bitrate; `1080p-hq` remains opt-in.
- Account profile/UI uses gamertag/display/real name and gamerpic only; the Microsoft account email
  is no longer displayed or persisted.
- Reorganized the native client into a documented hexagonal core/adapters layout with host tests
  for core policy, ports and adapters; obsolete prototypes removed.
- Settings persist atomically via the storage adapter; search/filter/recent merging lives in
  shared core policy.
- Updated the app and Homebrew listing description to "Open-source native cloud gaming and Remote
  Play for webOS. No Chromium."

### Fixed

- Gamepads stay registered for the whole session while browsing PiP/Home/Settings or the stream
  menu, reporting neutral input while the UI owns input; returning no longer triggers the Xbox
  remote-play-started notification or leaks held navigation input.
- Modern webOS 5+ stream startup/stutter: NDL v2 waits for both audio and video before loading the
  combined pipeline, with a bounded audio-open fallback; video feed retries wait for a fresh IDR.
- Remote Play SDP compatibility: video offers keep the historical all-H.264-then-all-RTX payload
  order and only an explicit user cap is patched into `b=AS`; Auto/adaptive caps stay REMB-only,
  and REMB waits for video RTP/RTX so handshake no longer sends SSRC 0.
- SDP `b=AS` patching preserves CRLF/trailing newlines and inserts after `i=`/`c=` per RFC 4566;
  adaptive REMB evaluation runs every 3 s; transient audio `NOT_READY`/`OVERFLOW` drops are no
  longer counted or logged as feed errors.
- Paused/background sessions drop incoming media and RTCP, suppress keyframes, adaptive windows,
  REMB and audio while keepalive continues; resume re-applies the bitrate cap once and requests one
  keyframe.
- Delivery gaps crossing the 3 s adaptive window are preserved; debug state snapshots are safe
  while a session is starting; paused PiP fallback no longer floods keyframe requests.
- Prevented service-side resolution drops by capping the frame metadata decode timestamp delta at
  10 ms in the 60 Hz input report.
- Error screen no longer draws the duplicate hint line, and the OK label is contextual; empty
  console lists return focus to tabs; dropped artwork requests release their key so covers retry.
- Home three-way navigation fixes: Confirm on Consoles selects it, Right reaches Settings, Confirm
  opens Settings; Settings opens on row 0 and Restore defaults is confirmed.
- Spanish localization activates correctly; Settings offers System plus all ten locales; cursor
  idle hide still runs after key input.
- Cloud region changes defer while a live session pins tokens; background stream errors end the
  session safely; diagnostic log files are debug-only.
- Preview IPKs register and launch on webOS: `appinfo.json` and package versions stay numeric
  (`0.1.11`), so the app is recognized; hyphenated `-preview` metadata is rejected and legacy
  `-preview` arguments are normalized.

### Removed

- Committed UI preview gallery and guide (`UI_PREVIEW.md` and `docs/ui-preview/`) removed from the
  repository; deterministic preview tooling (`app/preview/`, `tools/render-ui-preview.sh`) remains.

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
  asset and preview rules in `brand/README.md`. Identity is explicitly an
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

[Unreleased]: https://github.com/batjeciftci/openxcloud/compare/v0.4.2...HEAD
[0.4.2]: https://github.com/batjeciftci/openxcloud/compare/v0.4.1...v0.4.2
[0.4.1]: https://github.com/batjeciftci/openxcloud/compare/v0.4.0...v0.4.1
[0.4.0]: https://github.com/batjeciftci/openxcloud/compare/v0.3.1...v0.4.0
[0.3.1]: https://github.com/batjeciftci/openxcloud/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/batjeciftci/openxcloud/compare/v0.2.1...v0.3.0
[0.2.1]: https://github.com/batjeciftci/openxcloud/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/batjeciftci/openxcloud/compare/v0.1.11...v0.2.0
