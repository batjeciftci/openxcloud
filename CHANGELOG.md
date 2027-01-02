# Changelog

All notable changes to this project are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project
adopts [Semantic Versioning](https://semver.org/) from the first public release
(see [`SEMVER.md`](docs/SEMVER.md)). The first public pre-release is `0.1.0`;
`1.0.0` is the first major stable release.

## [Unreleased]

### Added

- Proactive D-pad, remote, and pointer-accessible **Diagnostics** action (plus `Menu` shortcut) and a `Quit app?` `Back` confirmation guard on non-cancellable `Screen::SignIn` and startup `Screen::Error` screens across all platforms, along with a real headless `App` + `FileStorage` E2E host test suite (`test_shell_accounts`) and a static hygiene gate banning `std::move(` inside conditional `defer_ui_worker_transition`/`queue_ui_worker_transition` lambda captures.
- Linux Desktop automatic Wayland/EGL selection for VA-API DMABUF zero-copy (`SDL_GetVersion`-aware for `sdl2-compat` and legacy SDL2 with clean X11/GLX fallback), fail-closed AppImage ELF validation plus a `--appimage-extract-and-run --version` smoke gate, and cross-OS Desktop self-restart helpers (`Linux`, `macOS`, `Windows`).
- Android on-screen touch controls: dedicated `L3` and `R3` thumbstick-click buttons and a 1-tap `QuickMenu` button accessible in both Visible and Collapsed overlay modes while preserving `CompanionController` and `GoogleCastController` mode gating (#163; pending physical Android device verification).

### Fixed

- Fixed multi-account switching (`App::switch_account`) use-after-move that emptied `target_id` and caused false `Session expired`, `storage_write_failed`, and `Back`-exits-app loops; added non-clearing `retarget_storage_scope` for atomic same-account slot migration off `App::m_`, serialized `FileStorage::save`/`remove` writes with strict allowlisted path-free error codes (`storage_write_failed:invalid_key`, `:enospc`, `:eacces`, `:enoent`, `:erofs`, `:eexist`, `:symlink`, `:io`), and compacted Sign-In/Error layouts for 130% UI scale and narrow landscape viewports.

## [1.14.0] - 2027-01-02

### Added

- Android API 30+ `AMediaCodec` `"low-latency"` decode tier with bounded fallback and per-slot multi-controller rumble routing (matching physical gamepad identity across up to 4 slots with `Api31RumbleHelper` and `Api26VibratorHelper` fallback while keeping `minSdk 21`, Android TV, and AAOS safe; pending physical Android hardware verification).
- Adaptive Opus audio jitter buffer (`AudioJitterPolicy`) in `packages/webrtc` that raises audio playout headroom smoothly during Wi-Fi jitter bursts and decays back to the user's configured `Audio buffer` floor (`SettingsState::kAudio`, live-updatable mid-stream) with downward hysteresis and pause-generation reset.
- 60-second Detailed Stats HUD sparkline/bar graphs (`RTT`, `DT`, `BR`) and recovery summary row (`REC / LOST / NACK / PLI`) rendered with pure `SDL_RenderFillRect`/`SDL_RenderDrawRect` primitives (zero extra `SDL_Texture` allocations, preserving the webOS 22-texture budget) across all platforms.
- Extra Library filters across all platforms: **Touch** (`capabilities.touch_controls`), **Mouse & keyboard** (`capabilities.mouse_keyboard`), and a **Genre** cycle chip (`All genres` -> sorted distinct catalog genres with graceful reload reset) with responsive non-overflowing layouts and full 2D D-pad parity across TV, desktop, tablet, and phone portrait/landscape.
- Controller tuning in **Settings -> Input** across all 9 locales: 4-level **Controller rumble** intensity (`Off`, `Low` 40%, `Medium` 70%, `Full` 100%) with proportional motor/trigger scaling and backwards-compatible `settings.json` migration, plus **Trigger sensitivity** (`Standard` / `Hair trigger`).
- Desktop **Display mode** (`Windowed` / `Fullscreen`) Settings contract (`PlatformCapabilities::supports_display_mode`, `WindowPort::set_fullscreen` / `is_fullscreen`, and `DesktopWindow` overrides) with live window-state synchronization across startup, Settings open, and viewport changes.
- Native macOS (`arm64` and `x86_64` `.app` bundles) and Windows (`x86_64` portable `.zip`) Desktop Preview ports with OS-native FFmpeg hardware decode probe chains (`VideoToolbox -> Software` on macOS, `D3D11VA -> DXVA2 -> CUDA -> Software` on Windows), Windows Per-Monitor-V2 HiDPI awareness and macOS Retina display-change tracking, persisted Desktop **Display mode** startup wiring, optional OS credential protection (Win32 DPAPI on Windows, opt-in `XC_DESKTOP_KEYCHAIN=1` macOS Keychain and Linux `libsecret` with transparent `tokens.json` migration and fail-safe `FileStorage` fallback), and macOS/Windows GitHub Actions CI and Release packaging (pending physical macOS/Windows GPU decode and live streaming verification).
- Toggleable `F8` Keyboard virtual Xbox controller (`DesktopKeyboardPad`, `"Keyboard (Virtual Xbox)"`) on Desktop so users without a physical gamepad can play and test streams without interfering with text search, OSK, `F1`/`Tab` stream menu, or `F11`/`Alt+Enter` fullscreen shortcuts, with automatic key release on focus loss, menu open, or toggle off.
- Optional clean-room GPU **Video upscaling** (`Off`, `Sharpen (RCAS)`, `FSR 1.0`) and **Sharpness** (`0%`, `25%`, `50%`, `75%`, `100%`, default `50%`) in **Settings -> Audio & video** across all 9 locales on Linux, Windows, macOS, and Android / Android TV (GLES 3.0+, hidden on LG webOS and Samsung Tizen, default `Off`, automatic safe fallback to standard scaling).
- Linux **VA-API -> OpenGL DMABUF/EGL zero-copy** video rendering (`AV_PIX_FMT_DRM_PRIME` + dynamic `libEGL.so.1` `R8`/`GR88` import with DRM format modifiers and RAII FD cleanup) with automatic CPU-transfer fallback on GLX or unsupported environments (verified live on Intel UHD Graphics Mesa Wayland/X11 EGL and GLX fallback).

### Changed

- Reduced the LG webOS ARMv7 release IPK size by ~655 KB (`-13.2%`, reclaiming ~686 KB headroom under the 5 MB Homebrew Channel limit) by stripping unneeded symbols from staged shared libraries (`release/scripts/stage-app.sh`), applying `-Os` to OpenXCloud webOS Release targets while keeping `third_party/install-webos` at `-O2`, and linking shipped SS4S modules with `-Wl,--gc-sections -Wl,--exclude-libs,ALL`.
- Broadened native macOS Desktop support (without OpenCore Legacy Patcher): `macos_x86_64` now targets **macOS 10.14 (Mojave)** and `macos_arm64` targets **macOS 11.0 (Big Sur)** with self-built SHA-256 pinned static OpenSSL 3.5.10 + static curl 8.12.1 and fail-closed Mach-O `minos` and dynamic dependency closure verification.
- Hardened Desktop CI and packaging workflows with fail-closed SHA-256 verification for all downloaded macOS build tarballs (`OpenSSL`, `curl`, `SDL2`, `FFmpeg`, `DejaVu` fonts) and Windows dependency cache invalidation on `release/scripts/build-desktop-windows.ps1` changes.

### Fixed

- Classified non-transient OAuth device-code and token storage write failures into structured non-secret `AuthError` codes instead of collapsing them into generic `auth.failed`, preserved `last_diag_error_` across failed account-switch Back recovery, and transitioned `last_diag_stage_` to `home` when Home publishes.

## [1.13.0] - 2027-01-01

### Added

- Native Linux Desktop and Steam Deck port (`XC_TARGET_PLATFORM=desktop`, zero Electron/Chromium): ships baseline `-march=x86-64` portable `.tar.gz` and Ubuntu 22.04 (glibc 2.35) `.AppImage` builds with FFmpeg H.264 hardware decoding (`VA-API -> VDPAU -> CUDA -> Software` probe chain with bounded one-shot runtime software fallback and `XC_DESKTOP_SW_DECODE=1` override), main-thread SDL2 NV12/IYUV video underlay compositing for fullscreen and rounded PiP, low-latency lock-free SPSC Opus-to-SDL2 audio with 3 ms click-free ramps, 3-tier SDL2 renderer fallback (`ACCELERATED|VSYNC -> ACCELERATED -> SOFTWARE`) for older PCs, resizable 1280x720 HiDPI startup with automatic borderless fullscreen on Steam Gaming Mode (`SteamDeck=1`, `SteamGamepadUI=1`, `GAMESCOPE_WAYLAND_DISPLAY`) or `--fullscreen` plus `F11`/`Alt+Enter` toggle, mouse cursor auto-hide during gameplay, and up to 4 hot-plug `SDL_GameController` gamepads with main/trigger rumble (pending physical Steam Deck Gaming Mode, VDPAU/CUDA hardware decode, and live Xbox streaming verification on desktop).

### Fixed

- Multi-account switching and Android TV sign-in hardening: disabled the broken "Sign in in browser" CTA on Android TV and AAOS (requiring portable form factors in `can_open_signin_in_browser`), removed superseded zombie roster slots on gamertag deduplication in `record_active_account_profile`, serialized `Auth::switch_storage_scope` under `refresh_mutex_ -> mutex_` while cancelling and quiescing `social_thread_` (nonblocking-safe on Tizen) across all account transitions, handled OAuth `expired_token` transparently with non-empty `refresh_token` validation, and added a recoverable Back path with localized 9-locale expiry and phone-browser SSO deduplication toasts (pending physical Google TV Streamer and live Microsoft multi-account verification).

## [1.12.0] - 2026-12-31

### Added

- Seamless background session preservation and auto-reconnect across Android, LG webOS, and Samsung Tizen: skips remote session `DELETE` on transient disconnects to keep live cloud sessions warm, defers reconnect cleanly while backgrounded until returning to foreground, runs bounded cancelable foreground auto-reconnect with localized `"Reconnecting to your session..."` status across all 9 locales, guards against accidental single-Back/pointer stream exits, and adds a `minSdk 21`-safe Android `StreamKeepAliveService` (`mediaPlayback` foreground service, disabled on AAOS where driving-safety background teardown remains immediate) (pending physical Android, LG webOS, and Samsung Tizen TV hardware verification).
- Configurable **UI scale** setting (`Auto`, `85%`, `100%`, `115%`, `130%`) in **Settings** across all 9 locales with live viewport and safe-insets rescaling and exact base video-canvas mapping for fullscreen and PiP playback across LG webOS, Samsung Tizen, and Android (`Refs #143`, pending physical TV and Android handheld hardware verification).

### Changed

- Replaced the misleading `"Unavailable"` cloud-game badge and call-to-action with `"Requires purchase"` across all 9 locales while keeping console and Bluetooth `"Unavailable"` states unchanged.

### Fixed

- Android handheld and API 31+ multi-motor gamepad rumble fallback: added `InputDevice.getVibratorManager()` multi-motor rumble with portable device `Vibrator` fallback for handhelds such as Odin 2 Portal, Retroid, and USB-C controllers (disabled on Android TV and AAOS, with clean rumble stop on stream exit; pending physical Android handheld hardware verification).

## [1.11.2] - 2026-12-31

### Fixed

- Samsung Tizen 5.5 1080p server-side enforcement on Cloud titles: added RFC 6236 `a=imageattr` recv bounds on 1080p-capped Cloud SDP video offers, sent explicit `userRequestedResolutionUpdate` control-channel aliases (`"1080"`, `"1080HQ"`, `"720"`) for 1080p-capped sinks (including 1080p fallback), cached 1440p decoder capability once at `App` startup to hide and clamp 1440p cleanly in Settings and diagnostics without UI-thread lock contention, and added 720p Settings guidance when the 8 s EMSS unsupported-resolution grace window escalates (`Refs #90`, pending physical Samsung Tizen 5.5 TV confirmation).

## [1.11.1] - 2026-12-31

### Fixed

- Map sequential Bluetooth gamepad buttons on webOS for the observed 045e:02e0:0903
  capability profile, including Guide, without changing other controller layouts.

## [1.11.0] - 2026-12-31

### Added

- Android Automotive OS (AAOS) parked-app support: added optional `android.hardware.type.automotive` manifest metadata (`automotive_app_desc.xml`, `distractionOptimized="false"`), `minSdk 21`-safe AAOS detection (`FEATURE_AUTOMOTIVE` / `UI_MODE_TYPE_CAR`), `FormFactor::Tablet` layout selection across ultrawide landscape and tall portrait car head-unit displays without orientation locking, disabled phone-only Cast/Companion sender and external-display controls on AAOS while keeping touch and physical gamepad input enabled, and safe-parked stream teardown (`BackgroundStreamAction::Stop` for active fullscreen/PiP streams and cooperative `CancelLaunch` for in-flight launches) when the car shifts out of Park or backgrounds the app (pending physical AAOS head-unit hardware verification).

### Changed

- Native touch-first mobile and portable UI/UX redesign (keeping `FormFactor::Tv` 1080p pixel-for-pixel identical): added explicit touch-input mode that hides 10-foot TV focus rings on touch taps, scrolls, `SDLK_AC_BACK`, and horizontal touch swipes while immediately restoring focus rings on physical gamepad or keyboard navigation; refined `PhonePortrait` and `PhoneLandscape` header/bottom-tab chrome, Home rhythm, and Game Detail layout while extending the `compute_logical_viewport` ultrawide aspect clamp to `3.0`; redesigned portable Settings into grouped cards with tactile pill toggle switches across all 9 locales; and wired deterministic `ScrollMomentum` inertia scrolling directly to Android `ScrollEnd` with immediate cancellation on touch-down and backgrounding (pending physical Android phone, tablet, and AAOS head-unit hardware verification).

### Fixed

- **Controllers** screen counted two connected controllers of the same model as one: the "Active controllers" list now has a row for every open controller, which lights up briefly when you press a button on it, and the status card names the controller in use instead of an untranslated "2 controllers".

## [1.10.0] - 2026-12-30

### Added

- Adaptive bitrate mode (`Balanced (Auto)` / `Performance` / `Quality (Fixed)`) in **Settings -> Streaming** across all 9 locales, powered by a pure C++17 AIMD `BitrateController` driving dynamic RTCP REMB from live ICE RTT, packet loss, and NACK bursts to cut Wi-Fi burst lag and bufferbloat across webOS, Tizen, and Android (pending live TV/device hardware verification on Cloud and Remote Play).

### Changed

- Animated all remaining static loading screens and skeletons without adding per-frame texture allocations: travelling shimmer and breathing comet glow on Game Launch / Queue / Remote Play bars, calm `Reduced`-tier sweep on legacy webOS 4 (`Minimal` stays static), active redraws for Home/Library/Consoles/GameDetail/Guide loading skeletons, `WaitingApproval` spinner gating, and lightweight pure-CSS loading rings on the Google Cast receiver and Tizen WASM cold-boot splash.
- Sped up CI and Release workflows by parallelizing `release.yml` jobs, extracting reusable composite actions, versioning widened dependency caches (`-v2-`) to skip redundant fetches on cache hits, adding `ccache` (200M cap), and skipping duplicate rolling preview publishes on release-metadata-only commits.

## [1.9.1] - 2026-12-30

### Added

- `Owned first` library sort option across all 9 locales alongside standalone Owned filtering.

### Fixed

- LG webOS 4.10.2 / K5LP startup crash (`SIGSEGV in libkadaptor delete_flow`): packaged SS4S `ss4s-lgnc.so` and `ss4s-pulse.so` fallback modules, honored `SS4S_ModuleCheck_NDL_WEBOS4` rejections on broken-jailer TVs missing `/dev/rtkmem`, and gated NDL `dlopen` helpers by active module name while keeping healthy webOS 4/5+ TVs on NDL (`Fixes #146`, pending physical LG K5LP TV confirmation).
- Samsung Tizen 5.5 EMSS 1080p escalation and `AddTrack` error 16/23 failures: capped Tizen 5.5 EMSS and Cloud SDP offers to 1080p H.264 L4.2 with RFC 6184 `max-fs`/`max-mbps`, added pre-open SPS caching and level inference, waited for async `SetSrc` attach before reopen `AddTrack`, and deferred cold-start failure teardown until Emscripten workers finish loading (`Refs #90`, pending physical Samsung Tizen 5.5 TV confirmation).
- Logitech G Cloud and 7-inch 1080p Android handheld UI scaling regression: added physical display metrics (`Display.getRealMetrics` on API 21-29 / `WindowMetrics` on API 30+) so 7-inch 16:9 1080p handhelds use `FormFactor::Tablet` (`1920x1080` layout) while keeping phones as `Phone` and TVs as `Tv` (`Fixes #143`, pending physical Logitech G Cloud confirmation).
- TV Search last-row 68 px clipping (`Fixes #132`), BYOG titles wrongly showing the Game Pass badge (`parse_titles` no longer merges `userSubscriptions` into `t.programs`), and obscured tile status badges when focused (moved to top-left with dark glass pill and `max_w` clamping clear of the favorite star).

## [1.9.0] - 2026-12-30

### Added

- `Google Cast (Experimental)` opt-in Settings toggle (off by default on portable devices via `FeatureFlags` / `settings.json`, persisted cleanly across sessions) gating portable Google Cast entry points and discovery until explicitly enabled.
- PII-free `receiver_stats` telemetry in the Google Cast Custom Receiver and sender session diagnostics (`decoder`, `fps`, `width`, `height`, `decodeMs`, `videoJbMs`, `audioJbMs`, `xboxRttMs`, `lanRttMs`) with zero tokens, IPs, or personal identifiers.
- Native Google Cast (CASTV2) Android Phone/Tablet sender service, Cast Picker, and Cast Controller screen (pure C++17, zero Gradle/AndroidX/Play Services, 0-byte impact on LG webOS and Samsung Tizen via `XC_ENABLE_GOOGLE_CAST=0`): implemented off-UI-thread `GoogleCastService` with dual-socket `_googlecast._tcp.local` mDNS discovery (video-out capability filtering and foreground-only two-bit `setCastDiscoveryMulticastLock()`), Cloud Gaming and Remote Play (`order_xhome_remote_candidates()`) split-signaling with zero auth tokens or PII leaving the phone, primary Route B `libdatachannel` 20-byte LE LAN UDP input with automatic 2.5 s Route A Cast JSON fallback, `xbox_rumble` controller forwarding, and clean `SessionTeardown` `DELETE` + `<= 50 ms` cancel/shutdown; added runtime `settings.json` `"cast_app_id"` (`^[0-9A-F]{8}$`) override and compile-time `XC_GOOGLE_CAST_APP_ID` build option; added `"Cast"` entry points on Game Detail and Consoles on Android phones and tablets (TV layouts unchanged), a Google Cast Picker modal with nearby Cast displays, `[Scan again]`, 1-tap `[External display / Cast screen]` shortcut, and inline unconfigured App ID guidance, and a matte dark `Screen::GoogleCastController` touch/physical gamepad surface with top-center `"Casting to {device}"` + `UDP`/`Cast` route badge + `[Stop]` confirmation, shared `SENSOR_LANDSCAPE` + low-latency `WifiLock` ownership, immediate input neutralization on `onPause()`, full account-isolation teardown, and 9-locale translations (pending physical Android phone -> Chromecast / Nest Hub / Google TV hardware verification).
- Android `Presentation` API External Display Mode for USB-C / HDMI / Miracast / Android system Cast on phones and tablets (pure Android Framework APIs, zero AndroidX/Gradle, zero webOS impact): added `DisplayManager` (`DISPLAY_CATEGORY_PRESENTATION`) monitoring and non-focusable fullscreen `ExternalVideoPresentation` (`FLAG_KEEP_SCREEN_ON | FLAG_FULLSCREEN | FLAG_NOT_FOCUSABLE`) with 16:9 Fit/Stretch layout, clean `onPause()`/`onDestroy()` dismissal and `onResume()` restoration, single active video surface arbitration (`pushActiveVideoSurface()`), and `nativeSetExternalDisplayState` JNI synchronization; implemented runtime API 24+ `dlsym("AMediaCodec_setOutputSurface")` hot-swap with zero-drop `note_surface_hot_swapped()` PLI sync and clean API 21-23 / error `stop_decoder_locked()` + IDR reconfigure fallback (verified zero direct `AMediaCodec_setOutputSurface` symbol linkage across all 3 ABIs); turned the phone screen into an opaque matte touch-controller stage with a top `"External display"` + `[Menu]` + `[End]` bar strictly clear of `AndroidTouchGamepad` controls and automatic collapse-lock when no physical pad is active; added a 1-tap `"External display / Cast screen"` shortcut in **Settings -> Streaming** on Android phones and tablets (`ACTION_CAST_SETTINGS` with `ACTION_DISPLAY_SETTINGS` fallback) localized across all 9 locales (pending physical USB-C / HDMI / Miracast Android phone and tablet hardware verification).

### Fixed

- Google Cast receiver latency and playback stability: enforced strict low-latency `playoutDelayHint = 0` / `jitterBufferTarget = 0` across video and audio receivers, prevented audio/video drift and duplicate control startup, hardened `receiver.js` / `GoogleCastService` teardown and input cadence, and kept `test_cast_receiver_e2e.py` verified against real Headless Chromium WebRTC.
- Fail-closed `FileStorage` hardening: enforced regular-file, `O_NOFOLLOW`, and size-cap checks on persisted storage reads and atomic writes.
- Google Cast CAF v3 launch timeout on real Google Nest Hub hardware: called `castContext.start({ disableIdleTimeout: true, maxInactivity: 3600, customNamespaces })` (using `cast.framework.system.MessageType.STRING`) before `castContext.addCustomMessageListener()` in `platforms/cast-receiver/receiver.js` so CAF v3 does not abort `start()` with `Invalid messageType for the namespace` before sending its internal `ready` event, wrapped CAF initialization in `try/catch` to surface startup errors on `#status`, tightened `test_cast_receiver_e2e.py` to enforce CAF v3 namespace-type and post-start registration rules, baked the published OpenXCloud Google Cast App ID `771890A5` as the default `XC_GOOGLE_CAST_APP_ID` (preserving `settings.json` `"cast_app_id"` and build-time overrides without letting unset `build-android.sh` env vars wipe the default), fixed a Stage 4 `mutex_` self-deadlock on SDP offer timeout/error cleanup in `GoogleCastService`, and added concise redacted PII-free Cast launch/stage/error logs in `CastV2Client` and `GoogleCastService` (pending physical Android phone -> Google Nest Hub retest after deploy).

### Changed

- Restructured the repository into a flat, compiler-enforced hexagonal monorepo (`packages/`, `platforms/`, `e2e/`, `release/`, `ci/`) with a root `CMakeLists.txt`, root `Makefile` (`doctor`, `boundaries`, `test`, `check`, `test-san`, `preview`), incremental CTest suites, deterministic UI preview PNGs, mechanical hygiene gate, and modularized Cast, Companion, Xbox auth, and TV shell units while keeping `homebrew/` and GitHub Pages `/cast-receiver/` URLs unchanged.
- Rehomed Wireless Phone Controller cleanly under **Controllers** (`Use as TV controller` on portable devices) and **Settings -> Input** (`Allow phone controllers` and `Pair phone controller` on TVs, preserving the existing `companion_receiver` setting and `conf/companion.json` paired-device store; `Phone controller for TV` on phones and tablets), simplified paired TV cards to `[Use as controller]` + `[Forget]` while keeping 1-click TV Approval (`Allow phone controller?`), PIN+QR pairing, 44-byte `"OXCI"` UDP input, `CompositeGamepadPort`, and `Screen::CompanionController` intact across all 9 locales.
- Gated sender-only companion UI and RPC code off LG webOS (`XC_ENABLE_COMPANION_SENDER=0`) to recover ARMv7 IPK size headroom while keeping the LG webOS Wireless Phone Controller receiver 100% functional.

### Removed

- Pruned unused UI icon bitmaps/declarators and retired legacy Beanjar E2E harness and scenario scripts (retaining the lightweight local `e2e/diagnostics/xc-diag` bridge CLI).
- Removed custom LAN Cast-to-TV (`cast_prepare`, `cast_launch`, `cast_stop`, Phone-to-TV stream handoff, `ReplaceConfirm`, `ControllerOffer`, `Stop on TV`, and LAN `Cast to TV` entry points on Game Detail, top header, Profile, and in-stream Quick Menu); receivers reject legacy `cast_prepare`/`cast_launch`/`cast_stop` requests cleanly with `StatusCode::Unsupported` (pending physical Android phone and LG webOS / Android TV hardware verification).

## [1.8.0] - 2026-12-30

### Added

- Wireless Phone Controller Mode UI and post-cast auto-offer: added a `[Controller]` action on paired TV cards advertising `caps::kController` in the Cast Picker (arranged in a 2x2 grid on `PhonePortrait` with full 2D D-pad parity and 3-button fallback for TVs without controller support); added a 1-tap post-cast `"No controller on TV"` prompt when `CastLaunch` returns `awaiting_controller: true` on controller-capable TVs so tapping `[Use as controller]` binds the phone and auto-resumes TV preflight; implemented the dedicated lightweight `Screen::CompanionController` surface with zero video/audio decoder allocation, a top-center status pill + `[Disconnect]` button positioned strictly clear of `AndroidTouchGamepad` shoulder and utility zones, multi-touch routing directly to the lock-free UDP sender in `SENSOR_LANDSCAPE` with `WIFI_MODE_FULL_LOW_LATENCY`, a Back/`[Disconnect]` confirmation overlay with touch-barrier swallow safety, immediate 3x fast-unbind teardown on `onPause`, sign-out, account switch, `Restore defaults`, and shutdown, stale `controller_bind` RPC cancellation, diagnostics state reporting, and 9-locale translations (pending physical Android phone and LG webOS / Android TV verification).
- Wireless Phone Controller core protocol and TV receiver: activated `controller_bind`, `controller_unbind`, `controller_bind_reply`, and `caps::kController` over the paired companion LAN trust store; added domain-separated `session_input_key` derivation, an explicit little-endian 44-byte binary `"OXCI"` UDP input protocol (128-bit constant-time HMAC-SHA256 verified before sequence checks, wrap-safe monotonic `uint32_t` replay/reorder rejection, 500 ms deadman neutralization, and 5000 ms auto-unbind with key cleansing) demuxed directly on UDP port 47961 with zero heap allocations and zero mutex locks on the hot path; added an off-UI-thread 32-bit atomic seqlock UDP sender API on `CompanionPort` with 150 ms keepalives and 3x authenticated `kFlagUnbind` fast teardown; and implemented `CompositeGamepadPort` (strict physical slot-0 priority with dynamic spillover to slots 1-3, `is_virtual_pad() == false`, and non-blocking TV connect/disconnect toasts across all 9 locales) wired into LG webOS and Android TV (pending physical TV and Android hardware verification).
- Legitimate `1440p60` H.264 Level 5.1 SDP offers and manual `25 Mbit/s` / `30 Mbit/s` bitrate caps: prepended H.264 High/Main Level 5.1 (`640033` / `4d0033`) with matching RTX recovery payload mappings in `select_h264_offers()` for `2560x1440` streams on modern decoders while keeping Level 4.2 for `1080p` and Baseline Level 3.1 for legacy webOS 4; extended `SettingsState::kBitrates` with `30000` and `25000` kbit/s manual caps (`30 Mbit/s` / `25 Mbit/s`) aligned with the 30 Mbit/s `1440p` Auto ceiling while seamlessly migrating saved `settings.json` values.
- Zero-friction Cast-to-TV UX: enabled the LAN Cast receiver by default on receiver-capable TVs (LG webOS and Android TV) when unset while preserving explicit saved `false` preferences and keeping Samsung Tizen receiver-disabled; added phone-initiated 1-click TV approval pairing (`pair_request`, `pair_status`, `pair_cancel`) with ephemeral X25519 key exchange, matching 4-digit visual verification codes on both screens, Allow-gated 32-byte `pair_key` derivation with constant-time HMAC proof verification, 10 s approved poll grace, strict anti-spam limits (single pending prompt, 30 s auto-expiry, 30 s per-peer and per-IP cooldown after Decline or Timeout, and `tv_busy` rejection during streaming, PiP, or sign-in), screenshot refusal while the TV approval modal is open, automatic post-approval game launch/handoff on phones with `[Enter PIN instead]` fallback, immediate prompt cancellation and pairing wipe on sign-out, account switch, and Restore defaults, and 9-locale translations (pending physical LG webOS, Android TV, and Android phone hardware verification).
- Native Android `AAudio` low-latency callback audio sink (API 27+ runtime-loaded via `dlopen("libaaudio.so", RTLD_NOW)` + `dlsym`, preserving `minSdk 21` with zero `DT_NEEDED: libaaudio.so` linkage and transparent SDL2 `AudioTrack`/`OpenSL ES` fallback): added pure host-testable 32-bit lock-free `SpscAudioRing` (16384 stereo frames / 64 KiB), real-time safe `AudioCallbackEngine` (prefill gating, `decimate_pcm_linear()` drift-shedding, non-pausing consumer-side backlog trim, and click-free 3 ms linear underrun fade-out / recovery fade-in carrying across short bursts), `BurstLatencyTuner` (`2*burst` initial device buffer tuning up to `4*burst` with 500 ms cooldown on XRun increases), and `AAudioRecoveryPolicy` (off-callback `AAUDIO_ERROR_DISCONNECTED` handling with up to 3 reopen attempts and 150 ms backoff before latching session fallback to SDL2, clean background close releasing MMAP tracks without consuming retries, and unified `take_buffer_range()` diagnostics for both AAudio and SDL2 paths) (pending physical Android and Android TV hardware verification).
- Continuous touch drag-scrolling and mouse-wheel scrolling on portable layouts (Library, Search, Settings, Consoles, and overflowing Game Detail): upgraded `ShellTouchGesture` to distinguish taps within 16 logical px slop from continuous vertical `ScrollDelta`/`ScrollEnd` drags and horizontal swipes without leaking into the in-stream menu; added pure clamped scroll math, D-pad focus re-sync, and resize re-clamping in `viewport_policy.hpp` and `LibraryGridLayout`; clipped scrolled content and hit targets (`ScopedClipRect` + `hover_clipped()`) strictly inside each screen's visible viewport with slim scrollbar indicators and live Library artwork prefetch while keeping `FormFactor::Tv` pixel-for-pixel and behavior-for-behavior unchanged (pending physical Android phone and tablet hardware verification).
- Local-network Cast-to-TV UI, pairing modals, and seamless Phone-to-TV stream handoff across LG webOS, Android TV, and portable Android: added Settings -> Streaming opt-in receiver controls (`Allow Cast from phones`, enabled by default on receiver-capable TVs with opt-out toggle in Settings, plus `Pair phone or tablet` modal displaying a 6-digit PIN, QR code, and LAN endpoint with 2-button unpair confirmation); added portable sender entry points (`Cast to TV` button on Game Detail, top-bar Cast icon, Profile row, Settings row, and in-stream Quick Menu `Cast to TV` action gated off on TVs) with a TV discovery/picker modal and touch/D-pad PIN and manual IP keypad; implemented the 4-stage conflict-free Phone-to-TV stream handoff (`CastPrepare` admission check before stopping the phone stream, quiesced teardown + 350 ms settle, `CastLaunch` with `Try again` / `Play here` recovery), DHCP IP/port refresh on discovery, screenshot refusal while pairing/cast modals are open, account sign-out / restore-defaults pairing wipe, foreground TV-only Android `CHANGE_WIFI_MULTICAST_STATE` `MulticastLock`, and 9-locale translations (`nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`) (pending physical LG webOS, Android TV, and Android phone hardware verification).

### Fixed

- Cloud `/play` `DeviceTypeNotAllowed` fast-fail, `dev.hw.sdkType` casing, and native Samsung BYO mTLS / real Tizen state hardening: skipped the wasted `1440p -> 1080p` retry when `/v5/sessions/cloud/play` returns `400 DeviceTypeNotAllowed`; fixed the `dev.hw.sdktype` -> `sdkType` typo in `make_device_info()`; reconciled cached `tokens.json` on BYO cert add/remove (immediately discarding `prefer_system_tls=true` / `samsung-cse` tokens when Samsung identity is inactive, and refreshing cached non-mTLS tokens once per session when a BYO cert is configured); rejected encrypted PEM private keys (`BEGIN ENCRYPTED PRIVATE KEY`, `Proc-Type: 4,ENCRYPTED`) in `load_client_cert_from_dir()`; added sanitized fallback warnings when Samsung login falls back to clean GSSV and sanitized logging when a pinned `preferred_region` overrides a Samsung CSE endpoint; set `allow_native_fallback = false` on post-login Samsung CSE catalog, session, and teardown DELETE requests; propagated the probed real Tizen OS version into `SamsungTvIdentity` and sent coherent Samsung TV login/API `X-MS-Device-Info` preserving modern `clientAppVersion`/`clientSdkVersion` without clobbering `1440p`; and documented Tizen `IDBFS` `/conf` and sideloaded `.wgt` `DeviceTypeNotAllowed` boundaries honestly in `README.md` and `docs/PLATFORM_CONTRACTS.md` (zero Samsung spoofing on non-Samsung devices; physical hardware verification pending).
- Samsung Tizen 5.5 EMSS 2560x1440 SPS track hang: exposed H.264 SPS `profile_idc` and `level_idc` in `H264AccessUnitInfo`; added `emss_video_mime_for_stream()` selecting H.264 High Level 5.1 (`avc1.640033`) for streams above 1080p or Level 4.2 while preserving High Level 4.2 (`avc1.64002A`) for 1080p/720p; deferred `EmssMediaSink` `AddTrack()` + `Open()` until the first accepted-epoch, non-background IDR+SPS arrives (bringing Tizen into architectural parity with LG webOS `Ss4sSink` and Android `MediaCodecMediaSink` and eliminating blind 1920x1080/L4.2 track opens); and added bounded, debounced mid-stream upward resolution jump recovery (`EmssVideoDecision::ReopenTrack` -> Pause-before-Close -> `recycle_source()` -> `AddTrack` -> `Open` with PTS timeline reset) while keeping downward and within-bounds ABR resolution switches on zero-interruption dynamic packet dimensions (pending physical Samsung Tizen 5.5 UE65TU7090UXRU hardware confirmation) (Refs #90).
- WebRTC RTCP/RTT and LG webOS 4 streaming hardening: moved audio RTCP Receiver Report processing and SRTCP sends out of `AudioRtpHandoff::incoming()` (`DtlsTransport::doRecv()` under `mRecvMutex` + `mTracksMutex`) onto `audio_media_thread_` while preserving zero-packet silent pause-resume resets; propagated per-packet receive-thread microsecond timestamps across `RtpReceivePipeline` and `RtpRecovery` into `RtcpFeedbackHandler` to eliminate multi-frame batch jitter spikes and post-queue `DLSR` skew; ignored incoming RTCP Sender Reports whose `sender_ssrc` does not match `media_ssrc_` once RTP has arrived so RTX SRs never pollute `lsr_`; throttled `Stream::sample_rtt()` in `background_loop()` to at most 1 Hz (250 ms initial acquisition retry) to prevent high-frequency `libjuice` lock contention during NACK recovery; and skipped redundant mid-stream fullscreen video area resyncs on `FormFactor::Tv` viewport resize events while preserving live PiP and portable rotation resyncs (pending physical LG webOS 4 hardware confirmation).

## [1.7.0] - 2026-12-29

### Fixed

- Cross-platform WebRTC transport hardening (`libdatachannel` + `libjuice` shared vendor patches): defaulted outgoing DTLS/SCTP/SRTP/SRTCP DSCP markings to CS0 (`0`) to prevent Wi-Fi WMM `AC_BK` background-queue starvation of SCTP input/SACK packets and per-packet `IP_TOS`/`IPV6_TCLASS` socket toggling; exposed peer-to-peer ICE STUN connectivity/consent RTT via `juice_get_rtt_ms()` and `rtc::PeerConnection::iceRtt()` (zero 64-bit atomics) and preferred it over SCTP SRTT in HUD `PING` and `RtpRecovery` via `select_effective_rtt_ms()` to eliminate RFC 4960 Delayed SACK `2xx ms` ping inflation on same-LAN Remote Play while keeping the legacy SCTP fallback cap when ICE RTT is unavailable; bumped UDP `SO_RCVBUF`/`SO_SNDBUF` requests to 2 MiB with 1 MiB fallback; added Android API >= 24 runtime `dlsym("getifaddrs")` / `"freeifaddrs"` interface discovery with `IFF_UP`/`IFF_RUNNING` filtering and automatic `SIOCGIFCONF` fallback on API 21-23; and surfaced sanitized `LAN` / `WAN` / `Relay` ICE path type in Detailed HUD with zero IP exposure (pending physical Android, LG webOS, and Samsung Tizen device verification).
- Streaming Wi-Fi latency, Android audio stutter recovery, RFC 3550 RTCP Receiver Reports, and Remote Play LAN ICE priority: added a foreground-scoped Android streaming `WifiLock` (`WIFI_MODE_FULL_LOW_LATENCY` on API 29+, `WIFI_MODE_FULL_HIGH_PERF` on API 21-28) with `WAKE_LOCK` permission to prevent 802.11 power-save spikes; fixed the PR #115 Android audio stutter regression by keeping already-running audio devices unpaused on `ClearAndQueue`, gating consecutive-drop escalation by both drop count (`>= 3`) and wall-clock duration (`>= max(100 ms, 2 * device_buffer_ms)`), and adding gentle bounded ~1.5%-3.1% linear-interpolated drift-shedding in `audio_fade_buf_`; replaced vendored `rtc::RtcpReceivingSession` with a shared Tizen-WASM-safe RFC 3550 `RtcpFeedbackHandler` and pure `RtcpReceiverTracker` attached to both video (90 kHz) and audio (48 kHz) tracks with proper first-packet `base_seq`, wraparound extended sequence numbers, real interarrival jitter, accurate loss accounting, and SR `LSR`/`DLSR` periodic + SR-triggered 32-byte RRs; rewrote xHome Remote Play SDP candidate priorities strictly by tier so `libjuice`'s `AF_INET6` local bonus cannot outrank RFC1918 IPv4 LAN hosts when IPv6 preference is off; and implemented Android `receive_buffer_kib()` UDP `SO_RCVBUF` probing plus best-effort Android streaming worker thread priorities (pending physical Android, LG webOS, and Samsung Tizen device verification).
- Settings GLES2 rendering, scrolling, hit-testing, and layout polish: cleared the full physical framebuffer and released cached backdrop layers on Settings entry to eliminate Android GLES2 pillarbox/tile artifacts; enabled focus-driven vertical scrolling across all landscape modes when rows exceed viewport height while keeping non-scrolling TV views unclipped; clipped scrolled hit targets in Settings and Consoles so off-screen rows never steal taps from category tabs or Close X; persisted responsive Consoles scroll state; fixed narrow Portrait stepper-slider chevron/value collisions; and bounded Help Card wrapped lines inside card height.
- Android in-stream Quick Menu, touch controls, and HUD compositing: stopped revealing hidden touch controls from immediately actuating buttons underneath; added a post-menu-close touch barrier across the visual close frame and swipe-dismiss gestures; exposed lock-free `stream_menu_open()` state; added full-screen outside-tap scrim dismissal on the stream menu; composited the Android touch overlay through a single-surface post-draw hook so Performance HUD, toasts, and touch controls never wipe each other out; and separated virtual Touch Controls from physical controller presence so touch-only sessions suppress the `"Hold View + Menu for Guide"` hint.
- Portable rotation, pointer scaling, Library navigation, and startup orientation: resynced live PiP video surface geometry on viewport resize and safe-inset changes; anchored Portrait PiP cleanly above the 88 px bottom nav bar while keeping TV 1920x1080 coordinates pixel-exact; eliminated mouse and Samsung DeX pointer double-scaling when SDL logical size is active; added a Library mid-scroll Back shortcut jumping straight to the filter bar (second Back exits to Home); and set Android manifest `screenOrientation="unspecified"` to prevent portrait cold-start landscape flashes (pending physical phone, tablet, and TV verification).

## [1.6.0] - 2026-12-29

### Added

- Automatic device form-factor detection (`Tv`, `Phone`, `Tablet`, `Desktop`) and portable Android UX: added one-tap **Sign in in browser** (pre-filled `?otc=` code URL + clipboard copy fallback, keeping device-code polling alive across browser return, translated across all 9 locales), automatic virtual touch joystick/D-pad activation on stream start for non-TV touch devices without a physical controller, and bypassing the TV "No controller connected" prompt on touch phones and tablets (pending physical phone, tablet, and TV verification) (PR #118).
- Notify-only **Previous versions** rollback modal in Settings (showing current version, fixed GitHub Releases URL with scannable QR code, platform-specific rollback guidance, and async browser open where supported) plus polished **Restore defaults** confirmation and toast that keeps Xbox sign-in intact across all 9 locales (PR #119).

### Fixed

- Samsung Tizen 5.5 version detection, 1080p SDP priority, EMSS packet dimensions, and gamepad diagnostics: stopped `xcGetTizenVersion()` from calling `webapis.productinfo.getVersion()` (plugin version rather than Tizen OS version, which forced `modern_decoder=false`, `Auto (720p)`, `30 fps`, disabled rumble, and offered H.264 Baseline L3.1 first); preferred H.264 Level 4.2 ahead of L3.1 for 1080p streams even at 30 fps; stopped stamping unchanged dimensions on steady-state EMSS video packets while tracking keyframe SPS resolution changes; and added Tizen `gamepadconnected`/`gamepaddisconnected` listeners plus non-standard pad logging (pending physical Samsung QE65Q80T Tizen 5.5 confirmation) (Refs #90, PR #116).
- Cross-platform quick-menu Xbox Home button, Game Library filter visibility, and Android audio backlog recovery: delivered synthetic `kGuide` from the in-stream menu even when a physical or virtual touch gamepad is attached; unified active filter/sort pill highlights, checkmarks, persistent L2 tab accent bars, active-filter count badge, and shared `catalog_filter_selected()` across UI and diagnostics; and updated Android `MediaCodecMediaSink` to pause and re-prefill on `ClearAndQueue`, escalate sustained 3-frame `DropIncoming` streaks cleanly, and reuse a pre-reserved fade buffer (pending physical Android/TV confirmation) (PR #115).
- Startup boot chime reliability and speed across webOS 4, Android, and Tizen: optimized synthesis ~6.5x (`~75 ms` to `~12 ms` on host) with cooperative pad/sparkle cancellation, fixed transient background bounces inside the 0.40 s launch grace window stopping audio while video continues, added bounded `[200, 600]` ms hardware-drain grace in `BootChimePlayer::poll()`, and added startup audio driver/timing and Tizen Web Audio `AudioContext` diagnostics (pending physical webOS 4, Pixel, and Tizen verification) (PR #117, PR #119).

## [1.5.2] - 2026-12-29

### Fixed

- Artwork service shutdown and resume reliability: guarded `ArtService::stop()` and `ArtService::resume()` condition-variable notifications under `mutex_` to close lost-wakeup races across webOS, Tizen, and Android (PR #114).
- Samsung Tizen EMSS audio accounting parity: switched `EmssMediaSinkPolicy` audio tracking to symmetric two-phase commit (`offer_audio()` + `note_audio_fed()`) so rejected or failed appends never inflate `audio_fed_samples_` or advance `audio_next_pts_` (pending physical Samsung Tizen TV confirmation) (PR #114).

### Changed

- Platform contracts, conformance tests, and CI vendor gates: added `docs/PLATFORM_CONTRACTS.md`, cross-platform media-sink conformance tests (`test_media_sink_contract.cpp`), fail-closed changed-path CI routing with cached host RTP tests (`rtp-recovery`, `rtp-receive`), Chromium 69 ES2018 JS and expanded WASM opcode gates, and stricter Samsung EMSS state-machine assertions in Tizen E2E (PR #112, PR #113).

## [1.5.1] - 2026-12-29

### Fixed

- Samsung Tizen 5.5 second-session EMSS frozen frame, productinfo privilege URI, and Samsung CSE probe scope: `EmssMediaSink` now pauses `HTMLMediaElement` before `Close()`, retries transient state-change refusals up to 1 s, detaches via `HasSrc()`-guarded `SetSrc(nullptr)` including in `~EmssMediaSink()`, and recreates `ElementaryMediaStreamSource` cleanly per session; `config.xml` now declares Samsung `http://developer.samsung.com/privilege/productinfo` for DUID availability; and Samsung CSE TLS probing and logging now run only for actual Samsung CSE hosts (pending physical Samsung Tizen 5.5 TV confirmation) (Refs #90, PR #110).
- Sign-in Retry feedback, device-code polling resilience, and Android system CA fallback: clicking Try again on `Screen::Error` when signed out now immediately transitions to a visible `Connecting...` busy state; device-code polling tolerates up to 5 consecutive transient network/5xx errors before failing and classifies connection, TLS, timeout, and service errors distinctly across all 9 locales; and Android falls back to `/system/etc/security/cacerts` via `CURLOPT_CAPATH` when the bundled CA file is absent or unreadable without weakening TLS verification (pending physical Android device confirmation) (PR #111).
- Host test reliability: bounded mock `cv.wait` waits and cancel checks in `test_startup_cache.cpp` to prevent rare CI hangs (PR #109).

## [1.5.0] - 2026-12-28

### Added

- Photo-friendly, PII-free Diagnostics Info dialog and fatal exception fallbacks across webOS, Tizen, and Android: added pure C++17 diagnostic card formatting and PII redaction (stripping tokens, XBL3.0 headers, URL userinfo, emails, IPv4/IPv6, MAC addresses, and sensitive key=value fields), an in-app Settings -> Diagnostics modal with 9-locale translations and last fatal error capture (cleared on sign-out/account switch), a Tizen Chromium 69 ES5 HTML fatal-error overlay gated to abort/WASM/pre-boot failures with clean Back/Close dismissal, and enriched Android startup AlertDialog plus chained UncaughtExceptionHandler previous-crash diagnostics dialog (pending physical LG webOS, Samsung Tizen, and Android/Android TV verification) (PR #108).

## [1.4.8] - 2026-12-28

### Fixed

- Xbox Cloud Gaming catalog playability and auth recovery: added Game Pass Essential/Core/Standard/Premium `userPrograms` codenames `DIA` and `EUROPA` alongside `CALLISTO` so non-Ultimate Game Pass subscribers no longer see every game marked unavailable on cloud gaming; stopped transient HTTP 403s from latching `cloud_unavailable_` for the full session (bounded 300 s cooldown reset on region/bypass change); checked expiry across all cached cloud tokens and pruned expired tokens on transient refresh failure so Remote Play fallback works cleanly; surfaced `owned_and_free` fetch errors when Game Pass returns 0 titles; and clamped device-code polling interval to at least 1 s (PR #106).
- Samsung Tizen screensaver prevention, EMSS recovery, and Aspect ratio: added Tizen `power` privilege with safe `tizen.power.request`/`release` screen keep-awake and `SDL_DisableScreenSaver()`, cleared `failed_` in `EmssMediaSink::close()`, added thread-safe `AudioDecoder` reset on close and background resume, switched EMSS `video_fed_` accounting to two-phase commit after append success, cleaned up retired tracks on back-to-back `close()`, and wired Aspect ratio Fit/Stretch to video `objectFit` (pending physical Samsung Tizen TV confirmation) (PR #107).
- Cross-platform parity: prioritized transparent EGL fallback tiers before opaque fallbacks on Android with warning logging, moved `AndroidGamepadPort` attach/disconnect callbacks outside `mutex_`, returned `false` from webOS `Ss4sSink` on drops/errors and mapped `SDL_SCANCODE_AC_BACK` to B, surfaced one-shot region-lock guidance on empty initial Home catalogs, and removed remaining blocking helper joins from Tizen `App::shutdown()` (PR #105).

## [1.4.7] - 2026-12-28

### Fixed

- Samsung Tizen 5.5 EMSS black video with live audio: `TizenWindow::open()` now requests an 8-bit WebGL alpha backbuffer via `SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8)` and aligns `#xc-video` and stage CSS transparency so `alpha=0` clears reveal the hardware EMSS video plane behind `#canvas`, plus idempotent `on_source_open()` guarding and an active `webgl_backbuffer_alpha` E2E assertion (pending physical Samsung Tizen 5.5 UE65TU7090UXRU and QE65Q80T confirmation) (Refs #90, PR #104).
- Android and Android TV choppy audio on large hardware AudioTrack buffers: `MediaCodecMediaSink` now stores and logs SDL returned `have.size`, honors full Audio buffer targets up to 100 ms instead of capping prefill at 40 ms, and scales audio prefill (`>= have.size + 20 ms`), drop watermark, and clear backlog off `have.size` to prevent silence-padding underruns on HDMI TV boxes and tablets (pending physical Android TV and tablet confirmation) (PR #103).
- CI and Release host tests: added `pkg-config` and `libopus-dev` so `test_audio_decoder.cpp` runs in CI instead of skipping (PR #103).

## [1.4.6] - 2026-12-28

### Fixed

- Samsung Tizen 5.5 EMSS streaming black screen: video and audio now use independent track
  locks and per-track open gating (`OnTrackOpen`/`OnTrackClosed` plus an `IsOpen()` check on source
  open), PCM audio packets are marked as key frames, packets use `AppendPacketAsync` with
  `OnAppendError` reporting with an automatic synchronous `AppendPacket` fallback, a 1500 ms
  legacy track-open fallback, and frames dropped before the track is open or before the first IDR
  are no longer counted as delivered video frames. Bounded append and track diagnostics were
  added to confirm real append progress in TV logs (pending physical Samsung Tizen 5.5
  UE65TU7090UXRU and QE65Q80T confirmation) (Refs #90, PR #102).
- Account region selection (`auth.cpp`): `preferred_region` choice no longer stops early at the
  first `isDefault` entry (PR #101).
- Android audio/video stability: MediaCodec input uses bounded `TRY_AGAIN_LATER` retries with a
  clean abort, audio drop headroom is wider with a 3 ms PCM fade-in, and the audio queue is
  prefilled while paused on open and resume (physical Android confirmation pending) (PR #101).
- Android keep-screen-on hardening on `SDLSurface`, `mVideoSurface` and `mLayout`, re-applied in
  `onResume`/`onWindowFocusChanged` and with `SDL_DisableScreenSaver` (physical Android
  confirmation pending) (PR #101).

## [1.4.5] - 2026-12-28

### Added

- Dedicated in-app Language setting in Settings (with native language names and live UI
  text cache refresh), separated from Stream language with clean migration of legacy
  settings (PR #97).

### Fixed

- Samsung Tizen 5.5 (Chromium 69 ARM32) compatibility: replaced all 64-bit `std::atomic` fields
  in Tizen-reachable code with `AtomicU64`/`AtomicI64` backed by Emscripten's spinlock-emulated
  64-bit atomics on fastcomp, lowered Binaryen's single `i64.atomic.store32` fold from prebuilt
  `libcurl-mt.bc`'s `Curl_resolv_timeout`, and added a hard `wasm-dis` build gate in
  `build-tizen.sh` enforcing zero `i64.atomic.*` opcodes in `xcloud-tizen.wasm` (pending physical
  Samsung Tizen 5.5 UE65TU7090UXRU hardware confirmation) (Refs #90).
- Android and WebRTC audio/video resilience: honor the Android audio target buffer (including
  20 ms) without whole-queue burst clears, recover from backward RTP timestamp discontinuities,
  enable Opus in-band FEC decoding, reset Opus on Android background resume, reopen audio on
  device removal, and re-arm keyframe recovery on MediaCodec input-full drops (physical device
  validation pending) (PR #98).

## [1.4.4] - 2026-12-28

### Fixed

- Samsung Tizen 5.5 TVs now start with a 64 MiB initial WebAssembly memory, a 256 MiB growth
  cap, a 4-worker pthread pool, and one artwork worker instead of 24 boot Workers and 128 MiB
  memory, targeting entry-level Tizen 5.5 black-screen startup exits (pending physical Samsung
  TV confirmation) (Refs #90).
- Samsung Tizen 9.0 cloud launch cancellation and TLS: per-thread POSIX TSD keeps cancellation
  scopes and CURL handles isolated across Workers under Emscripten fastcomp, and legacy saved
  Samsung CSE cloud tokens default to system TLS (pending physical Samsung Tizen 9.0 TV hardware
  confirmation).
- Samsung Tizen 9.0 WebRTC startup: libdatachannel, libjuice, and usrsctp Emscripten fixes avoid
  unsupported FIONBIO/SIOCGIFMTU/getifaddrs calls, use Tizen UDP interrupt sockets and
  default-route source-address discovery, and guard the shared RNG against collapsed
  thread-local races (pending physical Samsung Tizen 9.0 TV hardware confirmation).
- Tizen third-party patches now reapply and rebuild automatically when patch files change, and
  cached Android OpenSSL builds rebuild when the pinned OpenSSL version changes.
- Android TV SDL2 Java startup hardening (PR #95): cache empty manifest environment metadata,
  guard USB/Bluetooth HID initialization exceptions, and null-guard haptic InputDevice
  enumeration.

## [1.4.3] - 2026-12-27

### Added

- Optional bring-your-own Samsung TV TLS 1.2 client certificate support on webOS, Android,
  Android TV, desktop, and Samsung Tizen native sockets: place `samsung_mtls.pem` (full
  certificate chain) and `samsung_mtls.key` in the app's `conf/` directory to opt in. If the
  files are missing, incomplete, invalid, or rejected, Samsung BYO mTLS stays off and
  requests fall back to the existing clean flow.

### Fixed

- Samsung Tizen TVs now present the TV system client certificate on cloud requests, recover
  quickly when Samsung's restricted cloud endpoints are unavailable instead of stalling, send
  coherent Samsung TV device info, and explain `DeviceTypeNotAllowed` and cloud streaming
  time-limit disconnects clearly.

## [1.4.2] - 2026-12-27

### Fixed

- Fixed scrambled PS5 DualSense and DualSense Edge face buttons on Android 11 and earlier
  (SDL2 `050000004c050000e60c0000fffe3f80` and `050000004c050000f20d0000fffe3f80` legacy
  `Generic.kl` mappings) without altering Android 12+ `ffff3f00` mappings, and enabled
  PlayStation button prompts when Android reports a controller as `Wireless Controller`.
- Bumped Android OpenSSL from 3.5.0 LTS to 3.5.10 LTS to fix a 32-bit `armeabi-v7a`
  SIGSEGV in `aes_v8_set_encrypt_key` on ARMv8 AES Android TVs (Issue #87).

## [1.4.1] - 2026-12-27

### Fixed

- Remote Play (xHome) ICE candidate prioritization now assigns RFC 8445 host priorities to
  direct console LAN and Teredo-decoded IPv4 candidates instead of priority `1`, places
  private LAN host candidates first, demotes raw Teredo IPv6 (`2001:0000::/32`) below direct
  IPv4 when `Prefer IPv6` is off, deduplicates candidates by IP:port keeping the highest
  priority, and logs the sanitized selected ICE candidate pair type and family.
- Direct LAN Remote Play sessions using legacy ordered SCTP input no longer allow RFC 4960
  200 ms Delayed SACK inflation in `spinfo_srtt` to saturate `RtpRecovery` packet wait to
  180 ms, keeping packet recovery on LAN cadence while preserving honest RTT reporting in
  the HUD.
- LG webOS 5+ (`ndl-webos5` / NDL v2) runtime symbol lookup for `NDL_DirectAudioCheckBufferSize`
  and `NDL_DirectVideoSetArea` now checks `RTLD_DEFAULT` and `libNDL_directmedia2.so.1` before
  falling back to `libNDL_directmedia.so.1`, enabling startup audio burst trimming on NDL v2.
- D-pad Up and Down now move focus between the vertically stacked buttons in all confirmation,
  update, and two-button error modals (Quit app, Sign out, Remove account, Restore defaults,
  Unpair controller, End session, Restart Xbox, Update available/error, and two-button Error
  screens), while keeping Left and Right toggling for remote muscle memory.
- Hardened Android and Android TV startup against immediate logo-screen exits on MediaTek/Google TV hardware: added a 4-tier GLES2 EGL fallback ladder (`depth=0, stencil=0`), deferred the hardware video `SurfaceView` (`View.GONE`) until streaming starts, and added a diagnostic startup failure dialog on interactive fatal init errors.
- Guarded TrueType font header/table bounds and caught optional font load failures in `Ui::Ui()`, and bundled `DejaVuSans-Bold.ttf` in Android APKs so corrupt or incompatible OEM fonts in `/system/fonts` cannot abort startup.
- Preferred the Android `AudioTrack` SDL audio driver ahead of deprecated OpenSL ES on API 30+, allowed HAL period-size changes (`SDL_AUDIO_ALLOW_SAMPLES_CHANGE`), initialized SDL audio once to prevent `AudioDeviceCallback` subsystem thrashing, and guarded `SDLAudioManager` against uncaught `AudioTrack` exceptions.
- Patched SDL2 Android Java glue (`HIDDeviceManager` API 33+ broadcast receiver flags under `targetSdk 36`, `SDLControllerManager` null guards and mutable motion-range sort copy), disabled TV remote/accelerometer/HIDAPI joystick hints on Android, added `colorMode|layoutDirection|locale` to `android:configChanges`, and made `setOrientationBis()` a no-op on Android TV.
- Samsung Tizen TV game launch hang: cached network link hint, locale, and timezone offset on
  the main browser thread in `TizenPlatformPort`, proxied `open_url()` via `MAIN_THREAD_EM_ASM_INT`,
  and guarded `EmssMediaSink::set_display_area()` so worker threads never dereference `window`
  and throw `ReferenceError: window is not defined`.
- Samsung Tizen TV Settings and region-switch freezes: separated `Auth::mutex_` from network
  refresh serialization (`refresh_mutex_`) so blocking HTTP calls never hold `Auth::mutex_`
  and UI getters/region selectors never stall the Emscripten browser event loop.
- Samsung Tizen TV pthread pool exhaustion and main-thread join stalls: reaped finished
  `update_thread_`, `worker_`, and `startup_bg_thread_` workers immediately on the UI thread,
  bounded Tizen nested fan-out threads (catalog, startup, artwork, and libdatachannel thread
  pool), raised `PTHREAD_POOL_SIZE` to 24 with 512 KiB stacks, propagated `cancel_` inside
  `App::begin_background_join()`, and added a `CancelScope` to `Stream::keepalive_loop()`.
- Samsung Tizen TV periodic UI stalls from IndexedDB syncing: moved `ArtService`'s ephemeral
  disk cache out of `/conf` (`IDBFS`) to `/tmp/art-cache` (8 MiB cap in MEMFS) and replaced
  the unconditional 2-second `FS.syncfs` timer with dirty-gated persistence syncing.

## [1.4.0] - 2026-12-27

### Added

- Persisted `Aspect ratio` setting (`Fit (16:9)` default, `Stretch`) in Settings -> Audio &
  video, applied live without restarting the stream. On Android phones and tablets with
  ultrawide (19.5:9 / 20:9 / 21:9) or 4:3 displays, `Fit (16:9)` centers the video surface
  with pure black bars while `Stretch` fills the display edge-to-edge; Picture-in-Picture
  always preserves exact 16:9 logical coordinates.
- Samsung Tizen TV cloud identity: cloud offering login, catalog and session API requests on a real Samsung TV use the Tizen WebView fetch/XHR transport with the official `X-MS-Device-Info` `nativeAppVersion` (`4.55.962`), Tizen `os.name`, and `dev.hw.id` from `webapis.productinfo.getDuid()` when available, so the TV's system client certificate can be presented. Native libcurl fallback stays available without Samsung headers and Remote Play is unchanged.

### Fixed

- Android fullscreen video no longer stretches 16:9 streams across ultrawide phones or 4:3
  tablets by default, re-applies surface layout automatically on orientation, foldable and
  split-screen resizes, and clears the full physical GLES2 overlay surface to transparent
  outside the 1920x1080 logical viewport during fullscreen streaming.
- Top-bar account chip, Guide drawer profile row and Profile overlay now query real Xbox Live
  own presence (`userpresence.xboxlive.com`) asynchronously on Home load, account switch and
  overlay open instead of hardcoding a green `Online` state, accurately rendering `Online`,
  `Away`, `Appear offline`, `Offline`, or neutral `Signed in` (no status dot) when presence
  is unknown or unavailable.

## [1.3.0] - 2026-12-27

### Added

- Settings -> Streaming `Bypass region lock` option (`Off`, `Brazil`, `Japan`, `Korea`,
  `Poland`, `United States`) that sends a fixed country IP in `X-Forwarded-For` only on
  Xbox Cloud Gaming offering login requests, so accounts in unsupported regions can unlock
  cloud gaming without a VPN. Default is Off and it does not affect Remote Play, sign-in,
  profile, catalog, artwork, or update requests. Use at your own risk, like a VPN.

## [1.2.0] - 2026-12-27

### Added

- H.264 High Profile Level 4.2 (`profile-level-id=64002a`, with RFC 4588 RTX recovery) offered
  first in WebRTC SDP on modern 60 fps hardware under `Auto` and `Higher quality`, keeping
  `Compatibility` strictly Baseline and legacy webOS 4 decoders on Baseline/Main only.
- Universal `View + Menu` 350 ms hold chord during streaming to open OpenXCloud's In-Stream
  Guide across Android/handhelds, LG webOS, and Samsung Tizen without triggering the Xbox
  console's own Guide during Remote Play.
- One-click `Restart stream` action inside both Cloud Gaming and Remote Play In-Stream Guides
  to apply updated video quality, bitrate, codec, audio buffer, or local co-op settings
  immediately without returning to Home.
- `Extra large` (`1.28x`) text size option in Settings -> Account alongside `Normal` (`1.00x`)
  and `Large` (`1.14x`) for improved readability on handheld displays.
- Multi-account household profile switcher in the Profile overlay supporting up to 8 saved
  accounts with 2-click switching from Home, `Add account` device-code sign-in with Back
  cancellation and gamertag deduplication, isolated per-account tokens, startup cache and
  favorites under `conf/accounts/<id>/`, crash-safe legacy single-account migration with zero
  sign-out on upgrade, active-stream switch guard, and shared device-wide `settings.json`.
- Favorites / pinned games and Library sorting (`Default`, `A-Z`, `Recently added`,
  `Favorites first`) with atomic `favorites.json` persistence, a `Favorite` / `Favorited`
  toggle with toast confirmation on Game Detail, a `Favorites` filter pill and `Sort`
  cycle pill in Library, subtle top-right star badges on favorited cards, and pinned
  favorite prioritization on the Home lower spotlight shelf.
- Virtual multi-touch gamepad overlay and shell tap/swipe touch navigation on Android
  phones and tablets, with slot-0 physical controller merging and automatic hiding when a
  hardware controller connects or on Android TV devices.
- Live in-stream Performance overlay (`Off`, `Compact`, `Detailed`) in Settings -> Streaming
  and directly inside the In-Stream Guide drawer, displaying live resolution, FPS, ping,
  bitrate and packet loss (Compact) plus decode latency, jitter, codec, region and backend
  (Detailed) on an OLED-safe 1 Hz top-right strip with zero background ticks when Off.
- Non-blocking cloud queue wait-time indicator on the launch screen, querying `/v1/waittime`
  asynchronously alongside live session state polling and displaying the estimated wait time
  beneath the monotonic launch progress bar.

## [1.1.0] - 2026-12-27

### Added

- Native Android and Android TV (5.0+ / API 21-36) universal APK port (`armeabi-v7a`,
  `arm64-v8a`, `x86_64`, 16 KB page-aligned) with hardware H.264 decoding (`AMediaCodec`),
  AAudio (API 27+) / OpenSL ES (API 21-26) audio, Bluetooth/USB controller support, adaptive
  launcher icon and Leanback TV banner, bundled Mozilla CA store and DejaVu Sans font,
  live Picture-in-Picture, sticky immersive fullscreen, and `SDL_RENDER_DEVICE_RESET`
  texture recovery.
- `BuildConfig.DEBUG`-gated loopback diagnostics bridge and containerized KVM-accelerated
  Android TV API 36 emulator E2E runner (`tools/e2e-android.sh`); physical Android TV
  hardware validation remains pending.

### Fixed

- Safe WebRTC stream callback teardown (`Stream::stop()`) resets and releases
  libdatachannel handles while stream mutexes are still alive, fixing a Bionic FORTIFY
  abort on stream exit.

## [1.0.3] - 2026-12-27

### Changed

- 2D spatial TV remote and controller navigation across all shell screens:
  Settings moves `Left` from any row straight to the left category sidebar, `Confirm` flips
  boolean toggles immediately and toggles inline edit mode (with active slider/arrow highlight)
  on multi-value and slider rows, `Right` on action rows never accidentally activates them,
  `Up` on row 0 stays clamped, `Back` cleanly unwinds edit mode -> category sidebar -> close,
  and `LB`/`RB` switches categories directly while pointer clicks continue to activate or cycle
  rows without entering edit mode.
- Guide drawer separates vertical list navigation from the bottom 4-icon horizontal dock
  (`Left`/`Right` clamped on dock, `Up` returns to `Search`, `Down` from `Search` enters the
  dock, `Right` on vertical lists closes Guide, `Up` from `Profile` enters the tab bar, `Down`
  from the tab bar enters the first list item, and `LB`/`RB` switches Guide tabs).
- Top shell navigation adds instant `LB`/`RB` switching across `Home`, `Library`, `Search`,
  and `Consoles` from any shell screen (including inside Library's grid, filters, and Search
  keyboard) plus spatially aligned `Up` transitions into the top header bar.
- Library and Search 6-column grids clamp `Left`/`Right` strictly at row edges, the Search
  on-screen keyboard exits cleanly on `Up` (back to the search capsule) and `Down` (to the
  first search result), and the Controller Preflight modal separates vertical (`1 -> 0 -> X`)
  and horizontal (`0/1 -> X`, `X -> 0`) movement.

### Fixed

- Cloud and Remote Play launch progress bar is now strictly monotonic with smooth easing across
  all stages and no longer jumps backwards on intermediate or reordered status updates
  (`evaluate_launch_progress()` orders `"Starting cloud session"` ahead of queue/provisioning
  stages, and `job_connect_cloud()` no longer emits a premature `"Connecting stream"` before
  session creation). The non-launch Busy screen used for profile and sign-in loading replaces
  the sine-wave ping-pong bar with a one-way left-to-right indeterminate comet sweep.

## [1.0.2] - 2026-12-27

### Fixed

- Samsung Tizen Cloud catalog and Xbox Live auth requests no longer fail on real TVs with
  opaque transport errors (`http.transport` / `Couldn't reach Xbox Live`): HTTP response
  body limits are raised from 4 MiB to 16 MiB across native libcurl, Tizen bridge and E2E
  tooling with transparent libcurl gzip compression (`CURLOPT_ACCEPT_ENCODING`), the Tizen WASM
  build preallocates an Emscripten pthread pool (`-s PTHREAD_POOL_SIZE=12`) to prevent nested
  worker starvation during startup, real Tizen TV transport falls back along
  `curl -> fetch -> XMLHttpRequest` while keeping desktop release gating strict, and both
  catalog and Xbox Live auth transport failures surface a compact sanitized transport tag and
  reason (`[tizen:sock=<0|1> via=<path>]`).
- LG webOS legacy Bluetooth pairing (`bluetooth2`): Luna calls now capture bounded, MAC-redacted
  stderr for diagnostics, try `luna-send` with fallback to `luna-send-pub` on denial/empty
  responses, and probe `adapter/getStatus` before showing in-app pairing or scanning. Non-rooted
  webOS 4.x TVs cleanly fall back to the "Pair in TV Settings" screen with guidance to pair in
  TV Settings or via USB, and a powered-off adapter reports "Turn on Bluetooth in TV Settings,
  then scan again." instead of a generic timeout error.
- Library `Owned` tab and non-Game-Pass / Free-to-Play catalog handling: top-level Library tabs
  (`Recently played`, `My games`, `Owned`) are now mutually exclusive so selecting `Owned` after
  `Recently played` no longer yields an empty `kRecent | kOwned` intersection, D-pad navigation
  follows the two visual rows (tabs above filter pills), `home_catalog()` and `load_home()` keep
  `xgpuwebf2p` owned/free-to-play games and recents when `xgpuweb` fails, `userPrograms` entries
  (`F2P`, `FERDINAND`, `BYOG`) populate `free_to_play` and `owned` entitlements, and Home's
  featured shelf now surfaces up to 6 named playable catalog titles using single-source
  lower-shelf scroll geometry.

## [1.0.1] - 2026-12-27

### Fixed

- Samsung Tizen sign-in no longer fails before showing the device code on real TVs:
  Tizen Sockets are detected on the background pthread Worker that performs HTTP
  (`tizentvwasm.SocketsManager` + `HostResolverSync`) instead of the browser main thread,
  `curl_global_init()` is deferred to the first native Worker request, and Samsung's
  main-thread socket host bindings are disabled, with a Tizen-gated direct TV `fetch()`
  fallback when native Worker sockets are unavailable. Packaging now validates the
  preloaded `xcloud-tizen.data` assets and the widget uses the Samsung TV `tv-samsung` profile.
- Remote Play drops after about 3 minutes with `KickForNoClientConnection`: input sends a
  2 Hz unchanged-state keepalive report in both legacy and V2 modes, uses stream-relative
  wire timestamps instead of device uptime, and recovers V2 retransmits.
- Remote Play connection setup keeps legacy `input` negotiating max version 8 unless the
  service advertises V2 input (`useUnreliableInput` off), appends `/configuration`
  `serverDetails` console ICE candidates with exact `2001:0000::/32` Teredo filtering, and
  sends `VideoPreference` plus the preferred resolution update after authorization.
- LG webOS 3.5-3.9 sign-in TLS failures: IPKs bundle the Mozilla CA certificate store, and
  the app prefers the bundled `ca-certificates.crt` with an app-root lookup fallback before
  using the system store.
- "Couldn't load your profile": malformed, null or mistyped XSTS, profile and offering JSON
  no longer aborts sign-in or profile loading, Remote Play-only accounts can sign in with
  string or numeric durations, and the profile error label uses the correct apostrophe.

## [1.0.0] - 2026-12-26

### Changed

- Full 1:1 Xbox TV (XDS) C++17 + SDL2 UI overhaul across every post-boot screen: Top Shell
  Header, Home (5 recent tiles, 2x2 collage, and lower spotlight shelf), Library (chronological
  Today/Yesterday groups), Search (280x420 portrait posters and 40-key TV OSK), Remote Play
  (console cards and onboarding), Game Detail (hero art and capabilities), "Let's get ready"
  controller preflight modal, exact 1:1 Cloud and Remote Play provisioning launch screens
  (unobstructed hero art and glowing white progress bar), unified Home and in-stream Guide
  drawers, right-anchored Profile sheet, two-pane Settings with live PiP clearance, Sign-In,
  Controllers, Idle Warning, and Error, all on `#060709` XDS surfaces.
- Seamless `#000000` OLED BootIntro with the static OS splash removed: Signal Lime Arched Cloud
  X mark fill animation, Preview wave crest and pill on preview builds, a 400ms input-skip
  grace period, and a procedural Final C startup chime (SDL2 audio on webOS, Web Audio on
  Tizen) controlled by a persisted Startup sound setting.

### Added

- Samsung Tizen 5.5+ WebAssembly (`.wgt`) support on the shared C++17 core, UI, and WebRTC
  stack: EMSS hardware media sink, Tizen remote and Gamepad API input, Tizen 6.5+ Game Mode
  metadata, native libcurl over `tizentvwasm` sockets, IDBFS `/conf` storage, and containerized
  build and Chromium E2E for Tizen 5.5 and 6.5 (physical Samsung TV hardware validation
  pending).
- Unified Home and in-stream Guide with lazy Xbox Live `Achievements` and `Friends` tabs (60s
  TTL cache, zero gameplay polling), plus live recency and total playtime enrichment and a
  warm-start metadata cache.
- 29 compiled MIT-licensed Microsoft Fluent UI System Icons (`THIRD_PARTY_NOTICES.md` and
  `licenses/MIT-fluentui-system-icons.txt`), compiled 256x256 OpenXCloud Arched Cloud X mark,
  clean-room console silhouettes, monochrome `GAME PASS` / `EA Play` / `U+` badges, 7 XDS
  spring curves (`Full` / `Reduced` / `Minimal`), strict `<= 22` active artwork texture cap,
  High contrast and Text size accessibility settings, and full 9-language UI translations
  (`nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`).
- Notify-only Update Available modal with a scannable zero-texture QR code, LG Homebrew
  Channel launch with browser fallback on webOS, and a `.wgt` install hint on Tizen.

### Removed

- All stream telemetry UI surfaces (Performance HUD toggle and overlay, stream telemetry pills,
  and in-stream log overlay), while keeping opt-in local diagnostics and `Screen::Error`
  diagnostic logs.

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

[Unreleased]: https://github.com/batjeciftci/openxcloud/compare/v1.14.0...HEAD
[1.14.0]: https://github.com/batjeciftci/openxcloud/compare/v1.13.0...v1.14.0
[1.13.0]: https://github.com/batjeciftci/openxcloud/compare/v1.12.0...v1.13.0
[1.12.0]: https://github.com/batjeciftci/openxcloud/compare/v1.11.2...v1.12.0
[1.11.2]: https://github.com/batjeciftci/openxcloud/compare/v1.11.1...v1.11.2
[1.11.1]: https://github.com/batjeciftci/openxcloud/compare/v1.11.0...v1.11.1
[1.11.0]: https://github.com/batjeciftci/openxcloud/compare/v1.10.0...v1.11.0
[1.10.0]: https://github.com/batjeciftci/openxcloud/compare/v1.9.1...v1.10.0
[1.9.1]: https://github.com/batjeciftci/openxcloud/compare/v1.9.0...v1.9.1
[1.9.0]: https://github.com/batjeciftci/openxcloud/compare/v1.8.0...v1.9.0
[1.8.0]: https://github.com/batjeciftci/openxcloud/compare/v1.7.0...v1.8.0
[1.7.0]: https://github.com/batjeciftci/openxcloud/compare/v1.6.0...v1.7.0
[1.6.0]: https://github.com/batjeciftci/openxcloud/compare/v1.5.2...v1.6.0
[1.5.2]: https://github.com/batjeciftci/openxcloud/compare/v1.5.1...v1.5.2
[1.5.1]: https://github.com/batjeciftci/openxcloud/compare/v1.5.0...v1.5.1
[1.5.0]: https://github.com/batjeciftci/openxcloud/compare/v1.4.8...v1.5.0
[1.4.8]: https://github.com/batjeciftci/openxcloud/compare/v1.4.7...v1.4.8
[1.4.7]: https://github.com/batjeciftci/openxcloud/compare/v1.4.6...v1.4.7
[1.4.6]: https://github.com/batjeciftci/openxcloud/compare/v1.4.5...v1.4.6
[1.4.5]: https://github.com/batjeciftci/openxcloud/compare/v1.4.4...v1.4.5
[1.4.4]: https://github.com/batjeciftci/openxcloud/compare/v1.4.3...v1.4.4
[1.4.3]: https://github.com/batjeciftci/openxcloud/compare/v1.4.2...v1.4.3
[1.4.2]: https://github.com/batjeciftci/openxcloud/compare/v1.4.1...v1.4.2
[1.4.1]: https://github.com/batjeciftci/openxcloud/compare/v1.4.0...v1.4.1
[1.4.0]: https://github.com/batjeciftci/openxcloud/compare/v1.3.0...v1.4.0
[1.3.0]: https://github.com/batjeciftci/openxcloud/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/batjeciftci/openxcloud/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/batjeciftci/openxcloud/compare/v1.0.3...v1.1.0
[1.0.3]: https://github.com/batjeciftci/openxcloud/compare/v1.0.2...v1.0.3
[1.0.2]: https://github.com/batjeciftci/openxcloud/compare/v1.0.1...v1.0.2
[1.0.1]: https://github.com/batjeciftci/openxcloud/compare/v1.0.0...v1.0.1
[1.0.0]: https://github.com/batjeciftci/openxcloud/compare/v0.4.2...v1.0.0
[0.4.2]: https://github.com/batjeciftci/openxcloud/compare/v0.4.1...v0.4.2
[0.4.1]: https://github.com/batjeciftci/openxcloud/compare/v0.4.0...v0.4.1
[0.4.0]: https://github.com/batjeciftci/openxcloud/compare/v0.3.1...v0.4.0
[0.3.1]: https://github.com/batjeciftci/openxcloud/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/batjeciftci/openxcloud/compare/v0.2.1...v0.3.0
[0.2.1]: https://github.com/batjeciftci/openxcloud/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/batjeciftci/openxcloud/compare/v0.1.11...v0.2.0
