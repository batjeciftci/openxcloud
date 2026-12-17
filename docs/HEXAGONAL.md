# Architecture: hexagonal ports and adapters

Status: **implemented** in `native-app/` with one explicit adapter-to-adapter composition edge
(`transport/webrtc` composes `protocol/xbox` wire helpers). The core is platform-agnostic C++17
with no OS, JSON, network, media, UI, or thread headers; adapters depend inward on `core/ports`
and `core/domain`; composition roots choose the adapter set. Some ports are deliberately partial
bridges; the residual wiring is listed under "Known remaining boundaries".

## Dependency rules

1. **Core knows domain concepts** (Game, Console, Session, PlayerProfile, Gamepad, UiAction,
   SettingsState, StreamStats) and never wire names (`titleId`, `serverId`, `sessionPath`,
   `xgpuweb`, `transferUri`, `cloudgame_active`).
2. **Core is pure C++17** and compiles on a host compiler. `core/` must not include SDL, NDL,
   SS4S, evdev, curl, OpenSSL, libdatachannel, `nlohmann/json`, POSIX/OS headers, or use
   `<fstream>`, `<cstdio>`, `<ctime>`, `<atomic>`, `<mutex>`, `<thread>`, `<chrono>`, or call
   `getenv`/`fopen`/sockets/clocks. `StreamStats` is a plain value snapshot; the
   transport owns the atomic counters. Enforced by `tools/check-core-boundaries.sh` and the CMake
   target `check-core-boundaries` (dependency of `xc_core`); `xc_core`'s include directories
   contain only `core/`.
3. **Adapters implement ports and depend inward.** Shared I/O primitives are ports:
   `HttpPort`, `LogPort`, `StoragePort`, `ClockPort`, `WindowPort`, `ArtworkPort`,
   `SessionAuthPort`, `AuthPort`, `ConsoleControlPort`, `CatalogPort`, `SessionPort`, `SignalingPort`,
   `TransportPort`, `InputSourcePort`, `MediaSinkPort`, `AudioDecoderPort`, `DiagnosticsPort`,
   `UpdatePort`.
   - `core/ports/log_port.hpp` defines `LogPort` and adapter-facing log formatting; the
     composition root installs `adapters/platform/posix/log.hpp` (`PosixLog`) and adapters never
     include the posix logger.
   - `Auth` persists through `StoragePort`; `XboxAuthClient` implements `AuthPort`,
     `SessionAuthPort` and `ConsoleControlPort`; `CurlHttpClient` implements `HttpPort`; `XboxCatalogClient` implements
     `CatalogPort`; `XboxArtworkClient` implements `ArtworkPort`; `FileStorage` implements
     `StoragePort`; `PosixClock`, `SdlWindow`, `Ss4sSink`, and `AudioDecoder` implement the
     clock, window, media sink, and audio decoder ports. `HomebrewUpdateClient` implements the
     narrow `UpdatePort` (fixed HTTPS Homebrew release manifest; pure parser + core version/update
     decision) and `webos::open_browser_url` launches only validated release page URLs. `LocalDiagnostics : DiagnosticsPort`
     and the debug-only `VirtualInputSource : InputSourcePort` implement the opt-in local
     diagnostics surfaces.
4. **One platform per binary.** Adapter selection and feature gates stay in the composition root
   (webOS 4 NDL v1 vs webOS 5+ NDL v2, Bluetooth2 vs TV pairing, `cloudgame_active` only on
   webOS >= 8.3). Unused adapters are not linked.
5. **Explicit adapter-to-adapter edge.** `adapters/transport/webrtc` includes and links
   `adapters/protocol/xbox` for Xbox session wire helpers and HTTP response helpers. This is the
   only allowed sibling edge; it is allowlisted in `tools/check-core-boundaries.sh` and
   implemented by CMake `xc_transport_webrtc` linking `xc_protocol_xbox`. All other adapter
   targets link `xc_core` plus their own platform/third-party dependencies only.
6. **UI presenters stay testable.** Screens and layout draw from view models; input adapters map
   remote/gamepad events to semantic `UiAction`; pure navigation and policy live in
   `core/application/navigation.hpp`, `core/application/media_policy.hpp`,
   `core/application/network_policy.hpp`,
   `core/application/stream_metrics.hpp`, and `core/application/hud_format.hpp`.

```text
app/webos, app/host, app/preview   composition roots (wiring, capability probe, loop)
        |
        +-- adapters/protocol/xbox     wire ACL: auth, catalog, HTTP (CurlHttpClient), artwork client,
        |                              endpoints, SDP/ICE/control messages
        +-- adapters/transport/webrtc  libdatachannel peer, Stream, RTP recovery, AudioDecoder,
        |                              StreamSessionAdapter; composes protocol/xbox wire helpers
        +-- adapters/platform/webos    SS4S/NDL sink, SDL window, capability probe, network link/RX
        |                              probe, cloudgame_active, Luna/Bluetooth, screenshot helper
        +-- adapters/platform/posix    PosixLog + PosixClock adapters
        +-- adapters/input/{evdev,remote} raw gamepads + remote scancode -> UiAction
        +-- adapters/input/virtual     dev-only InputSourcePort queue for diagnostics automation
        +-- adapters/diagnostics/local opt-in local Unix-socket bridge (sanitized logs/state/screenshots)
        +-- adapters/ui/sdl            renderer, theme tokens, presenters/screens, artwork cache, i18n
        +-- adapters/storage/file      atomic 0600 writes, settings JSON store, FileStorage
        +-- adapters/fake              deterministic in-memory port fakes (host tests)
                         |
                  core/ports  (Auth, SessionAuth, Catalog, Session, Signaling, Transport, Media,
                               Input, Window, Storage, HTTP, Clock, Log, Artwork, Diagnostics)
                         |
                  core/domain + core/application
```

## Production wiring (webOS)

`app/webos/main_webos.cpp` is the composition root. It installs `PosixLog` (or, in debug mode, a
`DebugLogSink` that forwards to `PosixLog` and mirrors records into the bounded diagnostics ring),
creates `FileStorage` over `$HOME/conf`, `Auth` through `StoragePort`, `XboxAuthClient`,
`CurlHttpClient`, `XboxCatalogClient`, `XboxArtworkClient`, `SignInUseCase`, `CatalogUseCase`,
`StreamSessionAdapter` + `SessionUseCase`, `PosixClock`, `SdlWindow`, `AudioDecoder`, and
`Ss4sSink`, then passes ports/use cases to the app loop and UI adapter. Only in debug mode it also
creates `VirtualInputSource` and `LocalDiagnostics` and routes bridge actions through the virtual
input queue and production input handlers; release mode never constructs or starts the bridge.

| Production path | Wired through |
|---|---|
| Sign-in, profile restore, sign-out | `SignInUseCase` over `XboxAuthClient : AuthPort` |
| Manual console restart (Remote Play menu) | `XboxAuthClient : ConsoleControlPort` over `Auth::restart_console`, which reuses the Xbox Live/XSTS flow and SmartGlass `xccs.xboxlive.com/commands` |
| Cloud catalog, recently played, consoles, wait text | `CatalogUseCase` over `XboxCatalogClient : CatalogPort` |
| Cloud/console stream lifecycle | `SessionUseCase` over `SessionPort::start_*/stop` on `StreamSessionAdapter`, which creates/destroys the real `Stream`; `Stream` owns HTTP signaling, libdatachannel, the 5 s/PLI/REMB/keepalive loop and session `DELETE`. `SessionUseCase` enforces one active session (stopping/rejecting a replacement before starting, rolling back the port session if transport connect fails, and clearing all session/background/PiP state even when backend stop reports failure) and forwards background/PiP state with `TransportPort::set_background`/`set_picture_in_picture`. Pure `resolve_session_intent(active, requested)` compares `PlaySource` plus opaque game/console id: same target resumes the live app session without a new backend start, a different target stops the old session first, and no active target starts fresh. |
| Settings persistence | `FileStorage : StoragePort` with `settings_store` text serialization |
| Account token persistence and region pinning | `Auth` over `StoragePort`; region changes defer while a live session pins cached tokens |
| Window and gamepad-exclusive hint | `SdlWindow : WindowPort` (`cloudgame_active` only on webOS >= 8.3 while streaming) |
| Media output | `Ss4sSink : MediaSinkPort` receives an `AudioDecoder : AudioDecoderPort` constructed in the composition root: H.264 to SS4S/NDL and Opus to PCM inside the sink. `Stream::set_background` drops incoming media/RTCP before `RtcpReceivingSession` and suppresses periodic/ad-hoc keyframe/PLI requests, adaptive windows, REMB and audio decode/feed while its keepalive continues; resume re-applies the bitrate cap once. `Ss4sSink::set_background` also suppresses video/audio feed and keyframe requests. Live PiP is driven by the app loop moving the NDL plane (`set_display_area`); `Stream::set_picture_in_picture` only records its flag. Paused PiP fallback sets both sink and session background after an NDL area failure, and `media_policy.hpp` holds the shared policy plus bounded NDL v2 audio-open fallback |
| Artwork metadata and images | `ArtService` over `XboxArtworkClient : ArtworkPort` backed by `CurlHttpClient : HttpPort` |
| Update checker (notify only, no self-update) | `HomebrewUpdateClient : UpdatePort` over the fixed HTTPS Homebrew `apps.json` manifest; pure version/update decision and once-per-session auto-check gate in `core/application/update_check.*`; fixed release page URL built only from the validated version and opened via webOS Luna browser launch |
| Logging and refresh clock | `PosixLog : LogPort` normally (or `DebugLogSink : LogPort` wrapping it in debug mode); `PosixClock : ClockPort` for Home refresh scheduling and toast expiry |
| Grid/list focus movement | `navigate_focus` pure grid navigation helper |
| Remote input | SDL events through `adapters/input/remote/remote_input`; raw gamepads through `EvdevGamepad` callbacks owned by the app loop |
| Local diagnostics / preview bridge (debug opt-in only) | `LocalDiagnostics : DiagnosticsPort` on `$HOME/conf/diagnostics.sock` (0600 Unix socket, never TCP/LAN), `VirtualInputSource : InputSourcePort`, sanitized state/event hooks, SDL readback + optional webOS capture service; see `docs/DIAGNOSTICS.md` |

Known remaining boundaries, stated plainly:

- `InputSourcePort` has no production adapter yet; the webOS app loop still owns the raw
  `EvdevGamepad` callback adapter directly because its multi-pad state drives the stream input
  reports. The debug-only `VirtualInputSource` is the only `InputSourcePort` implementation; it is
  drained by the app loop through the same UI/application and stream input handlers.
- `Stream` still includes Xbox protocol wire helpers and concrete HTTP response types inside the
  allowlisted `transport/webrtc -> protocol/xbox` edge; extracting a full session-protocol port is
  future work.
- `StreamSessionAdapter` is a partial port bridge. `SessionPort` start/stop and
  `TransportPort` background/PiP flags, `request_keyframe`, `stats_snapshot`, and
  `network_trouble` are wired to `Stream`; `poll_state` returns the cached session.
  `authorize_transfer`, `keep_alive` and `connect` return success without doing work,
  `disconnect` is a no-op, `send_control` and `send_input` return false, `exchange_offer`
  fails with `session.signaling_internal`, and `exchange_candidates` returns empty. In production
  the app uses start/stop and background/PiP only; `SessionUseCase::negotiate` and
  `SessionUseCase::keep_alive` are covered by host fakes but are not called by the webOS
  composition root. `Stream` performs signaling, SDP/ICE exchange, peer setup and HTTP keepalive
  internally, and `Stream::stop` deletes the Xbox session.
- `Stream::set_picture_in_picture` stores a flag but does not alter transport behavior. Live PiP
  works through the app loop and `Ss4sSink::set_display_area`; paused PiP fallback is what sets the
  background flags that gate incoming media/RTCP and suppress keyframes, adaptive bitrate/REMB,
  RTP recovery and audio while keepalive continues.
- The app loop still takes the SDL `ui::Ui` presenter and owns `EvdevGamepad`; those are
  composition-root UI/input surfaces, not core dependencies.
- The debug diagnostics bridge is compiled into `xcloud-native` but constructed only when
  `XS_DEBUG` is set or `conf/debug` exists; `DebugLogSink` is installed only in that branch.

## Directory tree

```text
native-app/
  CMakeLists.txt                 target boundaries for core/adapters/apps
  core/
    domain/                      pure semantic types and invariants
      game.hpp                   GameId, ProductId, Game, Entitlement, GameBadge
      game_pass.hpp              GamePass membership
      catalog.hpp                CatalogOffering, CatalogFilterMask facets, CatalogQuery, GameCatalog
      recently_played.hpp        RecentlyPlayed, RecentlyPlayedEntry
      console.hpp                ConsoleId, ConsoleStatus, Console
      session.hpp                Session, SessionId, PlaySource, SessionState, SessionPhase, QueueInfo
      player_profile.hpp         PlayerProfile (no account email)
      auth.hpp                   AuthToken, AuthSession, SignInRequest
      input.hpp                  GamepadState, GamepadButton, PadAxis, UiAction
      stats.hpp                  StreamStats (plain snapshot values)
      errors.hpp                 DomainError, Result<T>
    ports/                       abstract interfaces over domain types
      auth_port.hpp session_auth_port.hpp catalog_port.hpp session_port.hpp
      signaling_port.hpp transport_port.hpp media_ports.hpp input_port.hpp
      window_port.hpp storage_port.hpp http_port.hpp clock_port.hpp log_port.hpp
      artwork_port.hpp diagnostics_port.hpp update_port.hpp
    application/                 pure orchestration/policy
      catalog_use_case.*         merge scopes, recent marking, multi-select AND filters, facet counts, search, filter_games, CatalogUseCase
      art_lookahead.hpp          pure next-page and vertical grid scroll/lookahead math for artwork prefetch
      text_wrap.hpp              pure UTF-8-aware wrapping and line-height math for labels, settings and dialogs
      preview_identity.hpp       preview-only placeholder profile text / console names (avatar photo retained)
      sign_in_use_case.hpp       device-code sign-in, restore/profile/sign-out lifecycle
      session_use_case.hpp       cloud/console start, optional signaling exchange, stop, background/PiP forwarding
      navigation.hpp             grid/list focus navigation over UiAction
      shell_focus.hpp            pure empty-Home/Consoles focus invariant and overlay/settings recovery
      media_policy.hpp           paused/background suppression and NDL v2 audio-open fallback
      network_policy.hpp         capability/link-aware Auto ceilings, loss/gap adaptation and clean ramp
      stream_metrics.hpp         bounded-window delivery gap, jitter, loss and recovery estimator
      hud_format.hpp             pure Performance HUD line formatting/redaction
      settings.hpp               SettingsState + effective quality/fps policy and locale list
      update_check.*             pure strict version parse/compare, update decision, fixed release URL and auto-check gate
      toast.hpp                  pure max-2 deduped toast queue with injected clock and paused-while-hidden expiry
      diagnostics_redaction.*    pure redaction for tokens/codes/emails/IPs/account identifiers/query secrets
      ui_automation.*            semantic action allow-list, exclusive lease and rate limiter
  adapters/
    protocol/xbox/
      xbox_protocol.*            wire parsers, endpoints, headers, SDP/ICE/control/message envelopes
      auth.*                     MSA device code, XBL/XSTS, offerings, region pinning, LPT,
                                 XboxAuthClient (AuthPort + SessionAuthPort)
      catalog.*                  XboxCatalogClient (CatalogPort)
      artwork_client.*           XboxArtworkClient (ArtworkPort) over HttpPort
      http.*                     libcurl helpers + CurlHttpClient (HttpPort)
    protocol/update/
      homebrew_manifest.*        pure apps.json parser selecting only the release package id
      update_client.*            HomebrewUpdateClient (UpdatePort), fixed HTTPS URL, bounded timeout/redirects
    transport/webrtc/
      stream.*                   libdatachannel session/peer, data channels, input reports, link-aware
                                 adaptive bitrate, keepalive loop, background media gate/suppression
      stream_pause_control.hpp   paused/resume transition, media gate flag and one-shot cap re-apply state
      stream_session_adapter.*   partial Session/Signaling/Transport port bridge over Stream
      rtp_recovery.*             RTCP NACK/RTX/PLI recovery with bounded reorder/missing maps
      audio_decoder.*            AudioDecoder (AudioDecoderPort), Opus to S16LE 48 kHz stereo PCM
    platform/
      webos/
        ss4s_media_sink.*        Ss4sSink (MediaSinkPort), PiP plane, background suppression,
                                 NDL audio/video fallback
        sdl_window.*             SdlWindow (WindowPort), fullscreen window/renderer, cloudgame_active
        webos_platform.*         capability probe, output-module selection, app paths, locale/tz
        webos_network.*          link hint (connectionmanager) and UDP receive-buffer probe
        webos_screenshot.*       optional executeOneShot full composite capture helper
        webos_luna.*             Luna/Bluetooth2 device discovery and pairing helpers
      posix/
        log.hpp                  PosixLog (LogPort) + on-screen log ring
        clock.hpp                PosixClock (ClockPort)
    diagnostics/local/
      diagnostics_local.*        opt-in local Unix-socket bridge, commands, lease/rate-limit/panic hooks
      diagnostics_protocol.*     newline JSON framing, flat request parser, state JSON, BMP/base64 helpers
      diagnostics_ring.*         bounded sanitized log ring with query filters
    input/
      evdev/input_evdev.*        raw evdev gamepad reader/hotplug
      evdev/gamepad_discovery.*  sysfs name/VID-PID and PlayStation detection
      remote/remote_input.*      SDL webOS scancodes -> UiAction / gamepad bits
      virtual/virtual_input.*    dev InputSourcePort queue (remote actions + pointer/semantic clicks)
    ui/sdl/
      ui.*                       SDL renderer, theme tokens, procedural icons/QR/text
      screens.*                  pure screen drawing/presenters and focus hit targets
      artwork.*                  ArtService metadata/artwork cache over ArtworkPort
      i18n.*                     translation table (all supported locales + English fallback)
    storage/file/
      atomic_file.*              temp+fsync+rename, 0600, parent-dir creation
      settings_store.*           JSON settings load/save (text + file helpers)
      file_storage.*             FileStorage (StoragePort)
    fake/fake_ports.hpp          deterministic fakes for ports
  app/
    webos/main_webos.cpp         webOS composition root and app loop
    host/main_host.cpp           desktop protocol-test client
    preview/ui_preview.cpp       deterministic BMP preview renderer (non-shipping)
  tests/                         host tests (run-host-tests.sh) + diagnostics CLI mock-bridge test
  tools/                         fetch/build/package/preview/boundary-check scripts, xc-diag CLI,
                                 xc-diag-scenario wrapper, diagnostics/scenarios/*.json
```

## CMake target boundaries

| Target | Depends on | Notes |
|---|---|---|
| `xc_core` | stdlib only | `core/application/*.cpp` (catalog, diagnostics redaction, UI automation, update decision); include path only `core/`; runs `check-core-boundaries` |
| `xc_storage_file` | `xc_core` | atomic file/settings/FileStorage adapter; JSON include internal |
| `xc_protocol_xbox` | `xc_core`, curl, Threads | protocol ACL; owns `nlohmann/json` include path; no storage link |
| `xc_update` | `xc_core`, curl | fixed Homebrew release manifest fetch + parser behind `UpdatePort`; JSON include internal; no token/device data |
| `xc_transport_webrtc` | `xc_core`, `xc_protocol_xbox`, libdatachannel, Opus | allowlisted composition edge for wire helpers; peer/session transport + RTP/Opus + partial session bridge |
| `xc_diagnostics_local` | `xc_core`, Threads | local Unix-socket diagnostics bridge + bounded ring; no SDL/network link; constructed only in debug mode |
| `xc_input_evdev` | `xc_core` | raw evdev adapter |
| `xc_input_virtual` | `xc_core` | debug/virtual `InputSourcePort` queue |
| `xc_input_remote` (webOS) | `xc_core`, SDL2 | remote scancode mapping |
| `xc_ui_sdl` (webOS) | `xc_core`, SDL2 | renderer/screens/artwork/i18n; stb/qrcodegen/JSON includes internal |
| `xc_platform_webos` (webOS) | `xc_core`, SS4S, SDL2, dl | Ss4sSink, SdlWindow, capability/network probes, Luna/Bluetooth, dev screenshot helper |
| `xcloud-native-host` (host) | `xc_transport_webrtc`, `xc_protocol_xbox`, `xc_core`, `xc_storage_file`, Threads | desktop protocol client |
| `xcloud-native` (webOS) | all adapters + `ss4s`, SDL2 | ships IPK; static libstdc++/libgcc, RPATH `$ORIGIN/../lib`; diagnostics bridge constructed only with debug opt-in; `XC_APP_VERSION` defines the displayed/compared build version |

UI preview (`app/preview/`) is built by `tools/render-ui-preview.sh` on the host and is
not linked into shipping binaries. The renderer defaults to the tracked fixture art under
`native-app/tools/preview/fixtures/` so clean checkouts produce the same art-populated previews
for development smoke/layout checks; published screenshot policy is in `docs/DIAGNOSTICS.md`.

## Wire to domain mapping

| Xbox wire term | Domain type/value | Adapter boundary |
|---|---|---|
| `titleId` | `GameId` on `Game::id` | `adapters/protocol/xbox` `parse_titles` |
| `productId` / `details.productId` | `ProductId` on `Game::product_id` | `parse_titles` |
| `details.programs`, `userSubscriptions`, `hasEntitlement`, `isFreeInStore`, `earlyAccessProductIds`, explicit cloud availability flags | `Entitlement` flags / `GameBadge` / `Game::cloud_playable` (conservative default false) | `parse_titles` |
| `xgpuweb`, `xgpuwebf2p` | `CatalogOffering::{GamePass, OwnedAndFree}` | `catalog` + `XboxAuthClient` credential mapping |
| `/v2/titles/mru`, `recent`, `recent_rank` | `RecentlyPlayed`, `Game::recent_rank` | `catalog` + application `mark_recent` |
| `v6/servers/home`, `serverId`, `powerState` | `Console`, `ConsoleId`, `ConsoleStatus` | `parse_consoles` |
| `sessionPath`, `transferUri`, `sessionId` | `Session`, `SessionId`, `SessionHost` | `session protocol` functions |
| `Provisioning`, `WaitingForResources`, `ReadyToConnect`, `Provisioned`, `Failed` | `SessionPhase` / `QueueInfo` / failure text | `parse_session_status` |
| `v5/sessions/cloud/play`, `v5/sessions/home/play` | `PlaySource::Cloud` / `Console` requests | `make_play_body`, `make_console_play_body`, `endpoints` |
| `POST {session}/sdp`, `ice`, `connect`, `keepalive` | internal `Stream` session methods (not `SignalingPort` in production) | `stream.*` via `xbox_protocol` wire helpers; `StreamSessionAdapter` `SignalingPort` methods are a residual bridge (`exchange_offer` fails, `exchange_candidates` empty) |
| device code/`user_code`/`verification_uri` | `SignInRequest` | `auth.*` + `XboxAuthClient : AuthPort` |
| MSA/XBL/XSTS/LPT tokens | opaque `AuthToken`/`AuthSession` and `SessionAuthPort` credentials | `auth.*` wire fields private |
| `cloudgame_active` window property | `WindowPort::set_gamepad_exclusive(bool)` | `SdlWindow` on webOS >= 8.3 only |
| NDL/SS4S output (modules `ndl-webos4`, `ndl-webos5`) | `MediaSinkPort`, `AudioDecoderPort` | `platform/webos/ss4s_media_sink` |
| evdev `eventN`, `js0`, scancodes | `GamepadState`, `UiAction` (`InputSourcePort` is currently only the debug `VirtualInputSource`) | `input/evdev` `EvdevGamepad` callbacks, `input/remote` |
| `Nexus`, `View`, `Menu` | `GamepadButton::kGuide`, `kView`, `kMenu` | `core/domain/input.hpp` |

## Core invariants

- `GameId`/`ProductId` are opaque value types; domain/application never parse or re-case IDs.
- `Game` has `id`, `product_id`, `name`, `artwork`, `entitlement` (`owned`, `game_pass`,
  `free_to_play`, `early_access`), `cloud_playable`, `recent`, `recent_rank`, `meta_loaded`.
  `cloud_playable` defaults false and honors explicit cloud flags first; absent flags fall back
  to cloud-catalog Game Pass program/entitlement, ownership or free-to-play facts, and duplicate
  Game records merge these facts instead of dropping later scope access. Cloud launch is guarded
  on it.
- `GamePass` carries membership/entitlement, never tokens or endpoints.
- `Console` has `id`, `name`, `type`, `status` (`Online`/`Standby`/`Offline`/`Unavailable`);
  unknown/empty `type` values render as the localized `Xbox console` fallback.
- `Session` always has a `PlaySource`, optional `GameId`/`ConsoleId`, `SessionState`, and
  `QueueInfo` while queued; wire lifecycle maps through `SessionPhase`.
- `PlayerProfile` never includes the account email; UI shows gamertag/display/real name
  and gamerpic only. Preview builds substitute placeholder profile text and console names
  through `preview_identity.hpp` while retaining the real avatar photo URL; published
  captures must still mask/replace personal avatar photos per `docs/DIAGNOSTICS.md`.
- Errors are `DomainError { code, message_key }` / `Result<T>`; raw HTTP/errno text never
  enters core.

## Verification guardrails

- `./tests/run-host-tests.sh` compiles and runs pure domain/application/protocol tests plus
  localized UI i18n, P0 network policy/stream metrics (including cross-window gaps)/HUD
  formatting/recovery timing/pause-resume control tests, the production media-sink background
  policy test, and diagnostics redaction/framing/action/lease/socket tests plus the mock-bridge CLI
  wait/scenario test, with no TV toolchain, SDL, curl or libdatachannel; CMake host build compiles
  `xcloud-native-host`; cross-build compiles the webOS binary and IPK. Current suite: 1178 C++
  checks across five host binaries plus 29 CLI checks.
- `tools/check-core-boundaries.sh` (CMake `check-core-boundaries`) rejects forbidden includes,
  OS/time/atomic I/O and wire vocabulary in `core/`, and rejects adapter-to-adapter includes
  except the documented `transport/webrtc -> protocol/xbox` edge.
- New platforms add `adapters/platform/<target>/` + `app/<target>/` reusing `core/`,
  `protocol/xbox`, `transport/webrtc`, `ui/sdl` presenters and `storage/file`; host tests
  run against `adapters/fake/` without new services.
