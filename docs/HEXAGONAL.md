# Architecture: hexagonal ports and adapters

OpenXCloud uses a platform-agnostic C++17 core with inward-only dependencies. Adapters
implement ports; composition roots select adapters and platform behavior. The explicit
adapter-to-adapter edges are `adapters/transport/webrtc -> adapters/protocol/xbox` for wire
helpers and `adapters/transport/webrtc` / `adapters/platform/webos -> adapters/media/timing`
for the shared lock-free debug timing header.

## Dependency rules

1. **Core owns domain concepts only:** `Game`, `Console`, `Session`, `PlayerProfile`,
   `Gamepad`, `UiAction`, `SettingsState`, `StreamStats` and related types. Core never
   contains wire names such as `titleId`, `serverId`, `sessionPath`, `xgpuweb`, `transferUri`
   or `cloudgame_active`.
2. **Core is pure C++17:** no SDL, NDL, SS4S, evdev, curl, OpenSSL, libdatachannel,
   `nlohmann/json`, POSIX/OS headers, filesystem, network, clocks, atomics, mutexes or
   threads. `StreamStats` is a plain snapshot value. `tools/check-core-boundaries.sh` and
   CMake target `check-core-boundaries` enforce this; `xc_core` only exposes `core/`.
3. **Adapters implement ports:** `HttpPort`, `LogPort`, `StoragePort`, `ClockPort`,
   `WindowPort`, `ArtworkPort`, `SessionAuthPort`, `AuthPort`, `ConsoleControlPort`,
   `CatalogPort`, `SessionPort`, `SignalingPort`, `TransportPort`, `InputSourcePort`,
   `MediaSinkPort`, `AudioDecoderPort`, `DiagnosticsPort` and `UpdatePort`.
   `core/ports/log_port.hpp` owns logging contracts; adapters do not include the POSIX logger.
4. **One platform per binary:** platform selection and capability gates stay in the
   composition root (webOS 3.5-4 NDL v1 vs webOS 5+ NDL v2, Bluetooth2 vs TV pairing,
   `cloudgame_active` only on webOS >= 8.3). Unused adapters are not linked.
5. **Sibling adapter edges:** `transport/webrtc` includes and links `protocol/xbox` for session
   HTTP/wire helpers; `transport/webrtc` and `platform/webos` include the shared lock-free
   timing header under `adapters/media/timing`. All other adapters link only `xc_core` plus
   their own dependencies.
6. **UI presenters stay testable:** screens render view models; input adapters emit semantic
   `UiAction`; pure navigation and policy live in `core/application/`.

```text
app/{webos,host,preview}           composition roots and loops
        |
        +-- adapters/protocol/xbox       auth, catalog, artwork, HTTP, wire parsers
        +-- adapters/protocol/update     Homebrew manifest parser and update client
        +-- adapters/transport/webrtc    Stream, RTP recovery, Opus, session adapter
        +-- adapters/media/timing        shared lock-free debug timing counter
        +-- adapters/platform/webos      SS4S/NDL sink, SDL window, probes, Luna/Bluetooth
        +-- adapters/platform/posix      clock and log ring
        +-- adapters/input/*             evdev gamepads, remote mapping, virtual input
        +-- adapters/diagnostics/local   local Unix-socket bridge
        +-- adapters/ui/sdl              renderer, theme, screens, artwork cache, i18n
        +-- adapters/storage/file        atomic 0600 settings/token storage
        +-- adapters/fake                deterministic host-test fakes
                         |
                core/ports -> core/domain + core/application
```

## Production wiring

`native-app/app/webos/main_webos.cpp` is the webOS composition root. It wires `PosixLog`,
`FileStorage` over `$HOME/conf`, `Auth`/`XboxAuthClient`, `CurlHttpClient`,
`XboxCatalogClient`, `XboxArtworkClient`, `SignInUseCase`, `CatalogUseCase`,
`StreamSessionAdapter`, `SessionUseCase`, `PosixClock`, `SdlWindow`, `AudioDecoder`,
`Ss4sSink`, the update client and the UI loop. Only with debug opt-in it also creates
`DebugLogSink`, `VirtualInputSource` and `LocalDiagnostics`.

| Path | Wiring |
|---|---|
| Auth/profile/sign-out | `SignInUseCase` over `XboxAuthClient : AuthPort`; tokens via `StoragePort` |
| Console restart | `XboxAuthClient : ConsoleControlPort` over `Auth::restart_console` and `xccs.xboxlive.com/commands` |
| Catalog/consoles/wait time | `CatalogUseCase` over `XboxCatalogClient : CatalogPort` |
| Cloud/console session lifecycle | `SessionUseCase` over `SessionPort` on `StreamSessionAdapter`; `Stream` owns signaling, WebRTC, keyframes, adaptive bitrate-cap/keepalive loops and session DELETE |
| Background/PiP | `SessionUseCase` and `TransportPort` flags gate media, RTCP, recovery, adaptive bitrate evaluation and REMB cap sends; `Ss4sSink` gates decode/feed; live PiP moves the NDL plane via `set_display_area` |
| Settings | `FileStorage : StoragePort` and `settings_store` |
| Warm start snapshot | `StartupCacheStore : StoragePort` (`cache/startup.json`, `cache/startup-avatar.bin`); pure validation/decisions in `core/application/startup_cache.*`; loaded/saved off the main thread |
| Window/gamepad hint | `SdlWindow : WindowPort`; `cloudgame_active` only on webOS >= 8.3 while streaming |
| Media | `Ss4sSink : MediaSinkPort` with `AudioDecoder : AudioDecoderPort`; H.264 to SS4S/NDL, Opus to PCM |
| Artwork | `ArtService` over `XboxArtworkClient : ArtworkPort` and `CurlHttpClient` |
| Updates | `HomebrewUpdateClient : UpdatePort` over the fixed manifest for the installed channel; pure decision in `core/application/update_check.*`; channel page URL only from validated fixed policy |
| Diagnostics | `LocalDiagnostics : DiagnosticsPort` on `$HOME/conf/diagnostics.sock`, debug-only virtual input and capture hooks |
| Input | `adapters/input/remote` and `EvdevGamepad` callbacks owned by the app loop |

Known partial boundaries:

- `InputSourcePort` has no production adapter. `EvdevGamepad` callbacks feed the app loop
  directly; only the debug `VirtualInputSource` implements the port.
- `StreamSessionAdapter` is a partial port bridge. `SessionPort` start/stop,
  `TransportPort` background/PiP flags, `request_keyframe` and `stats_snapshot` are wired;
  signaling/keepalive/connect stubs return success/empty/failure because `Stream` handles
  those internally. `SessionUseCase::negotiate` and `keep_alive` are covered by fakes, not the
  webOS composition root.
- `Stream::set_picture_in_picture` records a flag only; live PiP works through the app loop
  and `Ss4sSink::set_display_area`.
- The debug bridge and diagnostics code are compiled in but inert without debug opt-in.

## CMake target boundaries

| Target | Depends on | Notes |
|---|---|---|
| `xc_core` | stdlib | pure domain/application; include path only `core/`; runs boundary check |
| `xc_storage_file` | `xc_core` | atomic file storage, settings JSON, versioned startup snapshot cache; JSON include internal |
| `xc_protocol_xbox` | `xc_core`, curl, Threads | wire parsers/clients; owns JSON include path |
| `xc_update` | `xc_core`, curl | fixed channel manifest fetch/parser; no account data |
| `xc_transport_webrtc` | `xc_core`, `xc_protocol_xbox`, libdatachannel, Opus | allowed wire-helper edge; peer, RTP, audio, session bridge |
| `xc_diagnostics_local` | `xc_core`, Threads | Unix socket, ring, protocol; no SDL/network |
| `xc_input_evdev` / `xc_input_virtual` | `xc_core` | raw input and debug virtual queue |
| `xc_input_remote` | `xc_core`, SDL2 | webOS remote scancodes |
| `xc_ui_sdl` | `xc_core`, SDL2 | renderer, screens, artwork, i18n |
| `xc_platform_webos` | `xc_core`, SS4S, SDL2, dl | sink/window/probes/Luna/Bluetooth/screenshot |
| `xcloud-native-host` | transport, protocol, core, storage, Threads | desktop protocol client |
| `xcloud-native` | all adapters, SS4S, SDL2 | ships IPK; static libstdc++/libgcc; RPATH `$ORIGIN/../lib`; preview/debug defines |

UI preview (`app/preview/`) builds on the host with `tools/render-ui-preview.sh` and is not
linked into shipped binaries.

## Wire to domain mapping

| Wire term | Domain type/value | Boundary |
|---|---|---|
| `titleId`, `productId` | `GameId`, `ProductId` on `Game` | `parse_titles` in `protocol/xbox` |
| `details.programs`, `userSubscriptions`, `details.userPrograms`, `hasEntitlement`, `isFreeInStore`, `earlyAccessProductIds`, cloud flags | `Entitlement`, `GameBadge`, `Game::cloud_playable` | `parse_titles`; explicit flags or account access only, conservative default false |
| `xgpuweb`, `xgpuwebf2p` | `CatalogOffering::{GamePass, OwnedAndFree}` | catalog/auth mapping |
| `/v2/titles/mru`, recent rank | `RecentlyPlayed`, `Game::recent_rank` | catalog + `mark_recent` |
| `v6/servers/home`, `serverId`, `powerState` | `Console`, `ConsoleId`, `ConsoleStatus` | `parse_consoles` |
| `sessionPath`, `transferUri`, `sessionId` | `Session`, `SessionId`, `SessionHost` | session protocol |
| `Provisioning`, `WaitingForResources`, `ReadyToConnect`, `Provisioned`, `Failed` | `SessionPhase`, `QueueInfo` | `parse_session_status` |
| `v5/sessions/cloud|home/play` | `PlaySource::Cloud` / `Console` requests | `make_play_body`, `make_console_play_body`, endpoints |
| SDP/ICE/connect/keepalive | internal `Stream` methods | `stream.*` via protocol helpers; adapter stubs are documented partial bridge |
| Device code, `user_code`, `verification_uri` | `SignInRequest` | `auth.*` and `XboxAuthClient : AuthPort` |
| MSA/XBL/XSTS/LPT tokens | opaque `AuthToken`/`AuthSession` | private wire fields in `auth.*` |
| `cloudgame_active` | `WindowPort::set_gamepad_exclusive(bool)` | `SdlWindow`, webOS >= 8.3 only |
| NDL/SS4S modules | `MediaSinkPort`, `AudioDecoderPort` | `platform/webos/ss4s_media_sink` |
| evdev `eventN`, remote scancodes | `GamepadState`, `UiAction` | `input/evdev`, `input/remote` |
| `Nexus`, `View`, `Menu` | guide/view/menu buttons | `core/domain/input.hpp` |

## Core invariants

- `GameId` and `ProductId` are opaque; core never parses or re-cases IDs.
- `Game` stores ID, product ID, name, artwork, entitlement flags, `cloud_playable`, recent
  rank and metadata status. `cloud_playable` defaults false and is true only for explicit
  cloud flags/account access (ownership/entitlement, free-to-play, recognized account cloud
  programs); static Game Pass membership alone is not cloud playable. Duplicate records merge
  access facts; launch is guarded on this flag.
- `Console` has ID, name, type and status (`Online`/`Standby`/`Offline`/`Unavailable`);
  unknown types render a localized fallback.
- `Session` always has a `PlaySource`, optional game/console ID, `SessionState` and queue info
  while queued.
- `PlayerProfile` never contains the account email. Preview builds substitute placeholder
  profile text and console names while retaining the real avatar URL; publication still
  requires PII masking per `docs/DIAGNOSTICS.md`.
- Cached startup account data is never serialized with tokens and is published only while a
  refresh-token session exists; sign-out, auth rejection or unusable/corrupt cache versions
  clear or ignore it and fall back to sign-in or the cold network path.
- Errors use `DomainError { code, message_key }` / `Result<T>`; raw HTTP or errno text never
  enters core.

## Verification

```sh
cd native-app && ./tests/run-host-tests.sh
```

Host tests cover pure domain/application, protocol parsing, network/media/update policy,
diagnostics redaction/socket/CLI and packaging identity. `check-core-boundaries.sh` rejects
forbidden core includes and disallowed adapter edges. CMake host and webOS cross-builds verify
target boundaries. Device behavior (NDL/SS4S, evdev, Bluetooth2, SDL lifecycle) requires TV or
Beanjar verification and must be reported as not device-tested otherwise. webOS 3.9.3 is
container-verified in Beanjar (install, diagnostics, deterministic scenarios and NDL v1 video
and audio during a live cloud stream); real-TV verification remains pending.
