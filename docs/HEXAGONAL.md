# Hexagonal ports, wire mapping, and core invariants

For the flat package map, dependency DAG, and CMake targets, see
[ARCHITECTURE.md](ARCHITECTURE.md). This document records the wire-to-domain boundary,
production wiring, and core invariants.

## Allowed sibling adapter edges

All dependencies point inward to `packages/core/src/` (`xc_core`) except three explicit
adapter edges:

1. `packages/webrtc` -> `packages/xbox` for session HTTP and SDP/ICE/control wire helpers.
2. `platforms/tizen/adapters` and update HTTP on Emscripten -> `packages/xbox/src/http.hpp`
   for the Tizen HTTP transport adapter.
3. `packages/webrtc`, `platforms/{webos,tizen,android}/adapters` ->
   `packages/storage/src/platform/atomic64.hpp` and shared lock-free media timing counters.

## Production wiring

Each platform composition root (`platforms/webos/main_webos.cpp`,
`platforms/tizen/main_tizen.cpp`, `platforms/android/main_android.cpp`) injects concrete
adapters for `HttpPort`, `LogPort`, `StoragePort`, `ClockPort`, `WindowPort`, `ArtworkPort`,
`AuthPort`, `ConsoleControlPort`, `CatalogPort`, `SessionPort`, `TransportPort`,
`PlatformPort`, `GamepadBackendPort`, `MediaSinkPort`, `AudioDecoderPort`, `UpdatePort`,
`CompanionPort`, and (on Android phone/tablet) `GoogleCastPort` into `packages/shell/`.
Debug opt-in (`conf/debug` or `XS_DEBUG=1`) also attaches `LocalDiagnostics` and
`VirtualInputSource`.

Known partial boundaries:

- `InputSourcePort` is implemented only by the debug `VirtualInputSource`; production TV
  input flows through `GamepadBackendPort` and `PlatformPort` key mapping.
- `StreamSessionAdapter` bridges `SessionPort` start/stop, `TransportPort` background/PiP
  flags, `request_keyframe`, and `stats_snapshot`, while `Stream` owns SDP/ICE/keepalive
  internally.
- `Stream::set_picture_in_picture` records a flag; live PiP moves the hardware video plane
  via `MediaSinkPort::set_display_area`.

## Wire to domain mapping

| Wire term | Domain type/value | Owning boundary |
|---|---|---|
| `titleId`, `productId` | `GameId`, `ProductId` on `Game` | `packages/xbox` (`parse_titles`) |
| `details.programs`, `userSubscriptions`, `details.userPrograms`, `hasEntitlement`, `isFreeInStore`, cloud flags | `Entitlement`, `GameBadge`, `Game::cloud_playable` | `packages/xbox` (`parse_titles`); conservative default `false` |
| `xgpuweb`, `xgpuwebf2p` | `CatalogOffering::{GamePass, OwnedAndFree}` | `packages/xbox` |
| `/v2/titles/mru`, recent rank | `RecentlyPlayed`, `Game::recent_rank` | `packages/xbox` + `mark_recent` |
| `v6/servers/home`, `serverId`, `powerState` | `Console`, `ConsoleId`, `ConsoleStatus` | `packages/xbox` (`parse_consoles`) |
| `sessionPath`, `transferUri`, `sessionId` | `Session`, `SessionId`, `SessionHost` | `packages/xbox` |
| `Provisioning`, `WaitingForResources`, `ReadyToConnect`, `Provisioned`, `Failed` | `SessionPhase`, `QueueInfo` | `packages/xbox` (`parse_session_status`) |
| `v5/sessions/cloud\|home/play` | `PlaySource::Cloud` / `Console` | `packages/xbox` |
| Device code, `user_code`, `verification_uri` | `SignInRequest` | `packages/xbox` (`XboxAuthClient`) |
| MSA/XBL/XSTS/LPT tokens | opaque `AuthToken`/`AuthSession` | private wire fields in `packages/xbox` |
| `cloudgame_active` | `WindowPort::set_gamepad_exclusive(bool)` | `platforms/webos` (webOS >= 8.3 only) |
| NDL/SS4S, EMSS, `AMediaCodec` | `MediaSinkPort`, `AudioDecoderPort` | `platforms/{webos,tizen,android}` |
| evdev `eventN`, W3C Gamepad, SDL GameController | `GamepadState`, `UiAction` | `platforms/{webos,tizen,android}` |

## Core invariants

- `GameId` and `ProductId` are opaque; core never parses or re-cases IDs.
- `Game::cloud_playable` defaults to `false` and is `true` only for explicit cloud flags or
  recognized account cloud programs (`CALLISTO`, `DIA`, `EUROPA`, `F2P`/`FERDINAND`, `BYOG`);
  static Game Pass membership alone is never cloud playable. Launch is guarded on this flag.
- `Console` carries ID, name, type, and status (`Online`/`Standby`/`Offline`/`Unavailable`);
  unknown types render a localized fallback.
- `Session` always carries `PlaySource`, optional target ID, `SessionState`, and queue info.
- `PlayerProfile` never stores the account email.
- Cached startup snapshots (`conf/cache/startup.json`) never serialize tokens and publish
  only while a refresh-token session exists; sign-out, auth rejection, or corrupt versions
  clear them immediately.
- Errors cross ports as `DomainError { code, message_key }` / `Result<T>`; raw HTTP status
  text or `errno` never enters `packages/core/`.

## Verification

Run `make check` from repo root to execute `ci/scripts/check-core-boundaries.sh`,
`ci/scripts/check-hygiene.sh`, all host C++ suites, and Python packaging/E2E checks.
