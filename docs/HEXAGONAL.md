# Architecture: hexagonal ports and adapters

Status: **implemented** in `native-app/` with one explicit adapter-to-adapter composition edge
(`transport/webrtc` composes `protocol/xbox` wire helpers). The core is platform-agnostic C++17
with no OS, JSON, network, media, UI, or thread headers; adapters depend inward on `core/ports`
and `core/domain`; composition roots choose the adapter set.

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
   `SessionAuthPort`, `AuthPort`, `CatalogPort`, `SessionPort`, `SignalingPort`,
   `TransportPort`, `InputSourcePort`, `MediaSinkPort`, `AudioDecoderPort`, `DiagnosticsPort`.
   - `core/ports/log_port.hpp` defines `LogPort` and adapter-facing log formatting; the
     composition root installs `adapters/platform/posix/log.hpp` (`PosixLog`) and adapters never
     include the posix logger.
   - `Auth` persists through `StoragePort`; `XboxAuthClient` implements `AuthPort` and
     `SessionAuthPort`; `CurlHttpClient` implements `HttpPort`; `XboxCatalogClient` implements
     `CatalogPort`; `XboxArtworkClient` implements `ArtworkPort`; `FileStorage` implements
     `StoragePort`; `PosixClock`, `SdlWindow`, `Ss4sSink`, and `OpusAudioDecoder` implement the
     clock, window, media sink, and audio decoder ports.
4. **One platform per binary.** Adapter selection and feature gates stay in the composition root
   (webOS 4 NDL v1 vs webOS 5+ NDL v2, Bluetooth2 vs TV pairing, `cloudgame_active` only on
   webOS >= 8.3). Unused adapters are not linked.
5. **Explicit adapter-to-adapter edge.** `adapters/transport/webrtc` includes and links
   `adapters/protocol/xbox` for Xbox session wire helpers and HTTP response helpers. This is the
   only allowed sibling edge; it is allowlisted in `tools/check-core-boundaries.sh` and
   implemented by CMake `xc_transport_webrtc` linking `xc_protocol_xbox`. All other adapter
   targets link `xc_core` plus their own platform/third-party dependencies only.
6. **UI presenters stay testable.** Screens and layout draw from view models; input adapters map
   remote/gamepad events to semantic `UiAction`; pure navigation lives in
   `core/application/navigation.hpp`, `core/application/home_navigation.hpp`, and
   `core/application/media_policy.hpp`.

```text
app/webos, app/host, app/preview   composition roots (wiring, capability probe, loop)
        |
        +-- adapters/protocol/xbox     wire ACL: auth, catalog, HTTP (CurlHttpClient), artwork client,
        |                              endpoints, SDP/ICE/control messages
        +-- adapters/transport/webrtc  libdatachannel peer, Stream, RTP recovery, Opus decoder,
        |                              StreamSessionAdapter; composes protocol/xbox wire helpers
        +-- adapters/platform/webos    SS4S/NDL sink, SDL window, capability probe, cloudgame_active, Luna/Bluetooth
        +-- adapters/platform/posix    PosixLog + PosixClock adapters
        +-- adapters/input/{evdev,remote} raw gamepads + remote scancode -> UiAction
        +-- adapters/input/virtual     dev-only InputSourcePort queue for diagnostics automation
        +-- adapters/diagnostics/local opt-in local Unix-socket bridge (sanitized logs/state/screenshots)
        +-- adapters/ui/sdl            renderer, theme tokens, presenters/screens, artwork cache, i18n
        +-- adapters/storage/file      atomic 0600 writes, settings JSON store, FileStorage
        +-- adapters/fake              deterministic in-memory port fakes (host tests)
                         |
                  core/ports  (Auth, SessionAuth, Catalog, Session, Signaling, Transport, Media,
                               Input, Window, Storage, HTTP, Clock, Log, Artwork)
                         |
                  core/domain + core/application
```

## Production wiring (webOS)

`app/webos/main_webos.cpp` is the composition root. It installs `PosixLog`, creates `FileStorage`
over `$HOME/conf`, `Auth` through `StoragePort`, `XboxAuthClient`, `CurlHttpClient`,
`XboxCatalogClient`, `XboxArtworkClient`, `SignInUseCase`, `CatalogUseCase`,
`StreamSessionAdapter` + `SessionUseCase`, `PosixClock`, `SdlWindow`, `OpusAudioDecoder`, and
`Ss4sSink`, then passes ports/use cases to the app loop and UI adapter. Only in debug mode it also
creates `VirtualInputSource` and `LocalDiagnostics` (mirroring logs into the bounded sanitized ring
and exposing the local Unix socket) and routes bridge actions through the virtual input queue and
production input handlers; release mode never constructs or starts the bridge.

| Production path | Wired through |
|---|---|
| Sign-in, profile restore, sign-out | `SignInUseCase` over `XboxAuthClient : AuthPort` |
| Cloud catalog, recently played, consoles, wait text | `CatalogUseCase` over `XboxCatalogClient : CatalogPort` |
| Cloud/console stream lifecycle | `SessionUseCase` over `StreamSessionAdapter`, which maps the session ports onto the real `Stream`; `Stream` owns HTTP signaling and libdatachannel signaling/transport internals |
| Settings persistence | `FileStorage : StoragePort` with `settings_store` text serialization |
| Account token persistence and region pinning | `Auth` over `StoragePort`; region changes defer while a live session pins cached tokens |
| Window and gamepad-exclusive hint | `SdlWindow : WindowPort` (`cloudgame_active` only on webOS >= 8.3 while streaming) |
| Media output | `Ss4sSink : MediaSinkPort` with `OpusAudioDecoder : AudioDecoderPort`; paused/background keyframe suppression and bounded NDL v2 audio-open fallback use `media_policy.hpp` |
| Artwork metadata and images | `ArtService` over `XboxArtworkClient : ArtworkPort` backed by `CurlHttpClient : HttpPort` |
| Logging and refresh clock | `PosixLog : LogPort` installed once; `PosixClock : ClockPort` for Home refresh scheduling |
| Settings list and Home tabs | `navigate_focus` and `home_navigation.hpp` pure helpers |
| Remote input | SDL events through `adapters/input/remote/remote_input` |
| Local diagnostics / preview bridge (debug opt-in only) | `LocalDiagnostics : DiagnosticsPort` on `$HOME/conf/diagnostics.sock` (0600 Unix socket, never TCP/LAN), `VirtualInputSource : InputSourcePort`, sanitized state/event hooks, SDL readback + optional webOS capture service; see `docs/DIAGNOSTICS.md` |

Known remaining boundaries, stated plainly:

- `InputSourcePort` is defined for future cross-platform input; the webOS app loop still owns the
  raw `EvdevGamepad` callback adapter directly because its multi-pad state drives the stream
  input reports. The debug-only `VirtualInputSource` implements `InputSourcePort` and is drained by
  the app loop through the same UI/application and stream input handlers.
- `Stream` still includes Xbox protocol wire helpers and concrete HTTP response types inside the
  allowlisted `transport/webrtc -> protocol/xbox` edge; extracting a full session-protocol port is
  future work.
- `StreamSessionAdapter`'s `SignalingPort` and `TransportPort` methods are bridge methods because
  `Stream` performs signaling and peer setup internally during `SessionPort::start_*`;
  `SessionUseCase` currently drives start/stop and background/PiP state through the bridge.
- The app loop still takes the SDL `ui::Ui` presenter and owns `EvdevGamepad`; those are
  composition-root UI/input surfaces, not core dependencies.

## Directory tree

```text
native-app/
  CMakeLists.txt                 target boundaries for core/adapters/apps
  core/
    domain/                      pure semantic types and invariants
      game.hpp                   GameId, ProductId, Game, Entitlement, GameBadge
      game_pass.hpp              GamePass membership
      catalog.hpp                CatalogOffering, CatalogFilter, CatalogQuery, GameCatalog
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
      artwork_port.hpp diagnostics_port.hpp
    application/                 pure orchestration/policy
      catalog_use_case.*         merge scopes, recent marking, filter/search, CatalogUseCase
      sign_in_use_case.hpp       device-code sign-in, restore/profile/sign-out lifecycle
      session_use_case.hpp       cloud/console start, signaling hand-off, stop, background/PiP state
      navigation.hpp             grid/list focus navigation over UiAction
      home_navigation.hpp        3-tab Home bar cursor (Cloud / Consoles / Settings)
      media_policy.hpp           paused-PiP keyframe suppression and NDL v2 audio-open fallback
      settings.hpp               SettingsState + effective quality/fps policy and locale list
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
    transport/webrtc/
      stream.*                   libdatachannel session/peer, data channels, input reports, adaptive bitrate
      stream_session_adapter.*   Session/Signaling/Transport port bridge over Stream
      rtp_recovery.*             RTCP NACK/RTX/PLI recovery
      audio_decoder.*            OpusAudioDecoder (AudioDecoderPort), S16LE 48 kHz stereo PCM
    platform/
      webos/
        ss4s_media_sink.*        Ss4sSink (MediaSinkPort), PiP plane, NDL audio/video fallback
        sdl_window.*             SdlWindow (WindowPort), fullscreen window/renderer, cloudgame_active
        webos_platform.*         capability probe, output-module selection, app paths, locale/tz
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
| `xc_core` | stdlib only | `core/application/*.cpp`; include path only `core/`; runs `check-core-boundaries` |
| `xc_storage_file` | `xc_core` | atomic file/settings/FileStorage adapter; JSON include internal |
| `xc_protocol_xbox` | `xc_core`, curl, Threads | protocol ACL; owns `nlohmann/json` include path; no storage link |
| `xc_transport_webrtc` | `xc_core`, `xc_protocol_xbox`, libdatachannel, Opus | allowlisted composition edge for wire helpers; peer/session transport + RTP/Opus + session bridge |
| `xc_diagnostics_local` | `xc_core`, Threads | local Unix-socket diagnostics bridge + bounded ring; no SDL/network link; starts only in debug mode |
| `xc_input_evdev` | `xc_core` | raw evdev adapter |
| `xc_input_virtual` | `xc_core` | debug/virtual `InputSourcePort` queue |
| `xc_input_remote` (webOS) | `xc_core`, SDL2 | remote scancode mapping |
| `xc_ui_sdl` (webOS) | `xc_core`, SDL2 | renderer/screens/artwork/i18n; stb/qrcodegen/JSON includes internal |
| `xc_platform_webos` (webOS) | `xc_core`, SS4S, SDL2, dl | Ss4sSink, SdlWindow, capability probe, Luna/Bluetooth, dev screenshot helper |
| `xcloud-native-host` (host) | `xc_transport_webrtc`, `xc_protocol_xbox`, `xc_core`, `xc_storage_file`, Threads | desktop protocol client |
| `xcloud-native` (webOS) | all adapters + `ss4s`, SDL2 | ships IPK; static libstdc++/libgcc, RPATH `$ORIGIN/../lib`; bridge inert unless debug opt-in |

UI preview (`app/preview/`) is built by `tools/render-ui-preview.sh` on the host and is
not linked into shipping binaries.

## Wire to domain mapping

| Xbox wire term | Domain type/value | Adapter boundary |
|---|---|---|
| `titleId` | `GameId` on `Game::id` | `adapters/protocol/xbox` `parse_titles` |
| `productId` / `details.productId` | `ProductId` on `Game::product_id` | `parse_titles` |
| `details.programs`, `userSubscriptions`, `hasEntitlement`, `isFreeInStore`, `earlyAccessProductIds` | `Entitlement` flags / `GameBadge` | `parse_titles` |
| `xgpuweb`, `xgpuwebf2p` | `CatalogOffering::{GamePass, OwnedAndFree}` | `catalog` + `XboxAuthClient` credential mapping |
| `/v2/titles/mru`, `recent`, `recent_rank` | `RecentlyPlayed`, `Game::recent_rank` | `catalog` + application `mark_recent` |
| `v6/servers/home`, `serverId`, `powerState` | `Console`, `ConsoleId`, `ConsoleStatus` | `parse_consoles` |
| `sessionPath`, `transferUri`, `sessionId` | `Session`, `SessionId`, `SessionHost` | `session protocol` functions |
| `Provisioning`, `WaitingForResources`, `ReadyToConnect`, `Provisioned`, `Failed` | `SessionPhase` / `QueueInfo` / failure text | `parse_session_status` |
| `v5/sessions/cloud/play`, `v5/sessions/home/play` | `PlaySource::Cloud` / `Console` requests | `make_play_body`, `make_console_play_body`, `endpoints` |
| `POST {session}/sdp`, `ice`, `connect`, `keepalive` | signaling/session port calls | `xbox_protocol` + `stream` transport |
| device code/`user_code`/`verification_uri` | `SignInRequest` | `auth.*` + `XboxAuthClient : AuthPort` |
| MSA/XBL/XSTS/LPT tokens | opaque `AuthToken`/`AuthSession` and `SessionAuthPort` credentials | `auth.*` wire fields private |
| `cloudgame_active` window property | `WindowPort::set_gamepad_exclusive(bool)` | `SdlWindow` on webOS >= 8.3 only |
| NDL/SS4S output (modules `ndl-webos4`, `ndl-webos5`) | `MediaSinkPort`, `AudioDecoderPort` | `platform/webos/ss4s_media_sink` |
| evdev `eventN`, `js0`, scancodes | `InputSourcePort`, `GamepadState`, `UiAction` | `input/evdev`, `input/remote` |
| `Nexus`, `View`, `Menu` | `GamepadButton::kGuide`, `kView`, `kMenu` | `core/domain/input.hpp` |

## Core invariants

- `GameId`/`ProductId` are opaque value types; domain/application never parse or re-case IDs.
- `Game` has `id`, `product_id`, `name`, `artwork`, `entitlement` (`owned`, `game_pass`,
  `free_to_play`, `early_access`), `cloud_playable`, `recent`, `recent_rank`, `meta_loaded`.
- `GamePass` carries membership/entitlement, never tokens or endpoints.
- `Console` has `id`, `name`, `type`, `status` (`Online`/`Standby`/`Offline`/`Unavailable`).
- `Session` always has a `PlaySource`, optional `GameId`/`ConsoleId`, `SessionState`, and
  `QueueInfo` while queued; wire lifecycle maps through `SessionPhase`.
- `PlayerProfile` never includes the account email; UI shows gamertag/display/real name
  and gamerpic only.
- Errors are `DomainError { code, message_key }` / `Result<T>`; raw HTTP/errno text never
  enters core.

## Verification guardrails

- `./tests/run-host-tests.sh` compiles and runs pure domain/application/protocol tests plus
  localized UI i18n, the production media-sink background policy test and the diagnostics bridge
  redaction/framing/action/lease/socket tests plus the mock-bridge CLI wait/scenario test, with no
  TV toolchain, SDL, curl or libdatachannel; CMake host build compiles `xcloud-native-host`;
  cross-build compiles the webOS binary and IPK. Current suite: 470 C++ checks across four host
  binaries plus 29 CLI checks.
- `tools/check-core-boundaries.sh` (CMake `check-core-boundaries`) rejects forbidden includes,
  OS/time/atomic I/O and wire vocabulary in `core/`, and rejects adapter-to-adapter includes
  except the documented `transport/webrtc -> protocol/xbox` edge.
- New platforms add `adapters/platform/<target>/` + `app/<target>/` reusing `core/`,
  `protocol/xbox`, `transport/webrtc`, `ui/sdl` presenters and `storage/file`; host tests
  run against `adapters/fake/` without new services.
