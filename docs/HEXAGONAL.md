# Architecture: ports, adapters, and the semantic domain model

Status: **target architecture** for the 1.0.0 line and the Tizen/Android ports. It describes
how the current C++17 native client (`native-app/tv/src/`) is reorganized so the core is
platform-agnostic and uses product vocabulary instead of Xbox/wire terminology. The protocol
mapping remains documented in `native-proto/docs/PROTOCOL.md` and `native-app/README.md`.

## 1. Goals and dependency rules

1. **Core knows what a Game, Console, Session, Game Pass membership, and Recently Played
   list are — not what `titleId`, `serverId`, `sessionPath`, `xgpuweb`, or `MRU` mean.**
   Wire names and XML/JSON shapes stay in the protocol adapter.
2. **Core is platform-agnostic C++17** and compiles on a host with a plain compiler. It must
   not include SDL, Wayland, NDL, SS4S, evdev, curl, OpenSSL, libdatachannel headers,
   `nlohmann/json`, or POSIX/OS headers, and must not call `getenv`, files, sockets, or
   spawn processes.
3. **Adapters depend on core ports; core never depends on adapters.** Only the
   composition root (`app/webos/`, later `app/tizen/`, `app/android/`, `app/host/`) knows
   concrete adapters.
4. **One platform per binary:** compile-time feature gates/selection in the composition
   root pick the adapter set (e.g. webOS 4 NDL v1 vs webOS 5 NDL v2); unused adapter code is
   not linked, keeping the IPK under the 5 MB compressed target.
5. **UI is an adapter with pure presenters:** screen layout/state logic is testable without
   SDL; navigation actions are semantic (`Confirm`, `Back`, `Up`, `Down`, `Left`, `Right`,
   `Menu`), mapped from TV remote/Magic Remote/controller by input adapters.

```text
+---------------------------------------------------------------+
| app/webos (composition root: capability probe, wiring, loop)  |
+----------------------+------------------+---------------------+
                       |                  |
        +--------------v-----+   +--------v-------------------+
        | adapters/platform  |   | adapters/ui, input,        |
        | webos / tizen /    |   | storage, transport,        |
        | android / fake     |   | protocol/xbox              |
        +--------------+-----+   +--------+-------------------+
                       |                  |
                       +--------+---------+
                                |
                       +--------v---------+
                       | core/ports       |  abstract interfaces + domain types
                       +--------+---------+
                                |
                       +--------v---------+
                       | core/domain +    |  no OS, no JSON, no wires
                       | core/application |
                       +------------------+
```

## 2. Target directory layout

```text
core/
  domain/                 pure value types and invariants
    game.hpp              Game, GameId, ProductId, GameBadge, AccessLevel
    game_pass.hpp         GamePass (membership + included games)
    console.hpp           Console, ConsoleId, ConsoleStatus
    session.hpp           Session, SessionId, SessionState, PlaySource, QueueInfo
    recently_played.hpp   RecentlyPlayed (ordered entries), PlayerProfile
    catalog.hpp           GameCatalog, CatalogQuery, CatalogFilter
    input.hpp             GamepadState, GamepadButton, PadAxis, UiAction
    stats.hpp             StreamStats
    errors.hpp            DomainError (no errno/hTTP codes)
  ports/                  interfaces (virtual base or templates) over domain types
    auth_port.hpp, catalog_port.hpp, session_port.hpp, signaling_port.hpp,
    transport_port.hpp, media_ports.hpp (video/audio sinks), input_port.hpp,
    window_port.hpp, storage_port.hpp, clock_port.hpp, log_port.hpp, http_port.hpp
  application/            use cases orchestrating ports (no I/O of their own)
    sign_in_use_case.*, browse_catalog.*, search_games.*, recently_played.*,
    start_cloud_session.*, start_console_session.*, run_session.*,
    settings_use_case.*, navigation.*
adapters/
  protocol/xbox/          anti-corruption layer for Xbox wire formats
    wire/*.hpp            DTOs mirroring JSON/SDP names (titleId, details, servers, state)
    auth_client.*         MSA device code, XBL/XSTS, LPT, catalogue endpoints
    catalog_parser.*      wire JSON -> core::Game/Console (mapping in §3)
    session_client.*      /play, state polling, keepalive, DELETE, transferUri
    signaling.*           SDP/ICE exchange, control/message envelopes, input wire codec
  transport/webrtc/       libdatachannel, RTP recovery, Opus decode (implements transport + media feed)
  platform/webos/         SS4S/NDL video/audio sink, SDL2-webOS window, Luna/Bluetooth,
                          OS capability probe (webos_release, NDL v1/v2), app paths,
                          cloudgame_active window property
  platform/tizen/         (planned) Tizen media sink/window/lifecycle
  platform/android/       (planned) MediaCodec/AudioTrack/Android input
  input/evdev/            raw evdev gamepad source + hotplug (implements InputSourcePort)
  input/remote/           SDL/Magic Remote key -> UiAction / remote pad normalization
  input/gamepad/          physical pad + remote fallback arbitration, layout profiles
  ui/sdl/                 theme/tokens, procedural artwork, i18n table, screens/presenters,
                          renderer adapter
  storage/file/           tokens.json (0600, atomic temp+fsync+rename), settings.json,
                          cache dirs; StoragePort implementation
  fake/                   in-memory fakes for every port (host tests, previews)
app/
  webos/                  main_webos.cpp equivalent: probe -> wire -> run
  host/                   host tests / preview harness
```

The current prototype keeps `tv/src/` flat; this layout is the destination, not a
requirement for a big-bang rename. Migration can be incremental (§6).

## 3. Semantic domain model (anti-corruption boundary)

The protocol adapter translates Xbox wire names into domain names. Wire strings never leak
into core/domain/application or UI view models.

| Xbox / protocol technical name | Domain name | Meaning / notes |
|---|---|---|
| `titleId` | `GameId` | Opaque stable game identifier. Parsing/formatting stays in the adapter. |
| `productId`, `details.productId` | `ProductId` | Store product id; used for artwork/metadata lookup, not identity in core. |
| `title`, catalog entry, `CloudTitle` | `Game` | Catalog entry: id, name, artwork ref, badges, access flags, cloud availability. |
| `details.programs`, `userSubscriptions`, `hasEntitlement`, `isFreeInStore`, `earlyAccessProductIds` | `GamePass`, `AccessLevel`, `GameBadge` | Membership/entitlement concepts, not raw JSON arrays. |
| `xgpuweb`, `xgpuwebf2p` offering tokens | `CatalogOffering::GamePass`, `CatalogOffering::OwnedAndFree` | Which catalog scope/service token was used; GSSV detail stays in adapter. |
| `Get /v2/titles/mru`, `recent`, `recent_rank` | `RecentlyPlayed` | Ordered list of `RecentlyPlayedEntry { GameId, rank }`; most recent first. |
| `v6/servers/home`, `serverId`, xHome console | `Console`, `ConsoleId`, `ConsoleStatus` | A console linked to the account; used for `PlaySource::Console`. |
| `session`, `sessionPath`, `transferUri`, `sessionId` | `Session`, `SessionId`, `SessionHost` | A streaming session request/instance; host switching stays in adapter. |
| session state `Provisioning`, `WaitingForResources`, `ReadyToConnect`, `Provisioned`, `Failed` | `SessionState::{Starting, Queued, Connecting, Streaming, Failed}` | `QueueInfo` carries estimated wait/position/remaining playtime. |
| `v5/sessions/cloud/play` | `StartSession(PlaySource::Cloud, GameId)` | Use case/port call, not an endpoint name. |
| `v5/sessions/home/play` + `serverId` | `StartSession(PlaySource::Console, ConsoleId)` | Same use case, different play source. |
| `POST {session}/sdp`, `ice`, `connect`, `keepalive` | `SessionPort` / `SignalingPort` methods | `exchange_offer`, `exchange_candidates`, `authorize_transfer`, `keep_alive`. |
| `baseUri`, region | `ServiceEndpoint`, `CloudRegion` | Region selection is adapter-owned; core only receives endpoints via config/port. |
| device code / `user_code` / `verification_uri` | `SignInRequest` | `code`, `verification_url`, `expires_at`; QR generation is UI/application. |
| MSAL/XBL/XSTS tokens, refresh token | `AuthSession`, `AuthToken` | Opaque token values; only `AuthPort` sees wire token fields. Tokens persisted only via `StoragePort` with restrictive mode. |
| LPT / transfer token | `TransferToken` | Cloud session authorization token; adapter detail. |
| gamertag, gamerpic, profile | `PlayerProfile` | Display name + avatar reference; never account email. |
| `cloudgame_active` window property | `WindowPort::set_gamepad_exclusive(bool)` | Means gamepad buttons are not also remote keys; adapter-specific implementation. |
| `NDL`, `SS4S`, `esplayer` | `VideoSinkPort`, `AudioSinkPort` | Hardware decode sink abstraction; no NDL types in core. |
| `evdev`, `js0`, `eventN`, `SDL scancode` | `InputSourcePort`, `GamepadButton`, `UiAction` | Device discovery/reading in adapters; core sees normalized semantic events. |
| `Nexus`, `View`, `Menu`, `LB`, `RB`, `Guide` | `GamepadButton::{Guide, View, Menu, LeftBumper, RightBumper}` | Xbox-branded button labels mapped to neutral names. `A/B/X/Y`, D-pad, sticks, triggers can stay as generic pad labels in UI prompts via i18n. |

### Core invariants

- `GameId` equality/hash are value-based; the domain never parses IDs or assumes they are
  numeric/hex.
- `Game` accessors: `id`, `name`, `artwork`, `entitlement` (`owned`, `gamePass`,
  `freeToPlay`, `earlyAccess`), `cloudPlayable`, `recentRank` (optional).
- `GamePass` describes membership/catalog access (`active`, entitles cloud play of included
  games); it does not store tokens or endpoints.
- `Console` is identified by `ConsoleId`; `ConsoleStatus` is a domain enum mapped from the
  adapter (`Online`, `Offline`, `Unavailable`).
- `Session` always has `PlaySource`, an optional `GameId`, an optional `ConsoleId`, a
  `SessionState`, and `QueueInfo` while queued. Invalid transitions fail in domain/application
  logic, not in UI callbacks.
- `RecentlyPlayed` is an ordered domain collection mapping `GameId`s; the UI decides how
  many to show.
- Errors are `DomainError { code, message_key }` (message key resolves through i18n), never
  raw HTTP/errno strings. Wire error codes are mapped in the adapter.

## 4. Ports (core boundary)

Ports are small interfaces in `core/ports/`; all take/return domain types and `Result<T,
DomainError>` (or expected-like). Representative set (names may be tuned during migration):

| Port | Responsibility | Typical adapters |
|---|---|---|
| `AuthPort` | Begin device-code sign-in, poll completion, refresh/restore session, sign out (erase credentials), fetch player profile. | `protocol/xbox/auth_client`, `fake/AuthPort` |
| `CatalogPort` | List games for a scope, fetch metadata/artwork refs, waittime, recently played, consoles. | `protocol/xbox/catalog_parser`, `fake` |
| `SessionPort` | Create/start session, poll state, authorize transfer, keep alive, stop; expose session host changes. | `protocol/xbox/session_client`, `fake` |
| `SignalingPort` | SDP offer/answer exchange, ICE candidate exchange, control/message data. | `protocol/xbox/signaling`, `fake` |
| `TransportPort` | WebRTC peer connection, data channels (chat/control/input/message), RTP/RTCP events, keyframe requests, stats. | `transport/webrtc/libdatachannel`, `fake` |
| `VideoSinkPort` / `AudioSinkPort` | Open codec, feed access units/PCM, report capabilities, reconfigure, close. | `platform/webos/ndl` (SS4S), `fake` |
| `InputSourcePort` | Poll normalized gamepad/remote events, capability probe, hotplug; `set_gamepad_exclusive`/window coupling handled by window port. | `input/evdev`, `input/remote`, `fake` |
| `WindowPort` | Fullscreen window, event pump, overlay present, gamepad-exclusive property toggle. | `platform/webos/sdl`, `fake` |
| `StoragePort` | Load/save settings/tokens atomically in app-private dirs, cache location; no raw paths in core. | `storage/file`, `fake` |
| `HttpPort` | HTTP requests with headers/body; adapter owns TLS, timeouts, proxy/user-agent. | `protocol/xbox/http` (libcurl), `fake` |
| `ClockPort` / `LogPort` | Monotonic time/sleep and structured logging; deterministic in tests. | system, `fake` |
| `ArtworkPort` (optional) | Fetch/decode/cache cover images with size limits; procedural fallback stays UI-side. | `ui/sdl/artwork`, `fake` |

Application use cases (`core/application/`) own orchestration: sign-in lifecycle, catalog
loading/merging/filtering, search, recent list, starting a cloud or console session, the
streaming session loop, settings, and menu/navigation state. They return view models/state
snapshots to the UI and commands to the composition root; they perform no I/O directly.

### UI adapter specifics

- `adapters/ui/sdl/` implements screens (Home, Search, Consoles, Settings, Sign-in,
  Connecting, Streaming overlay) as pure layout/presenter functions over view models,
  plus an SDL renderer. Theme tokens (contrast, focus ring, radius, spacing, colors) and
  procedural artwork live here; i18n (`i18n.hpp/.cpp`) is UI-facing and called by presenters.
- Input adapters translate TV remote/Magic Remote/controller/keyboard into
  `UiAction`s for navigation and `GamepadState` for the stream. Focus is part of the
  navigation state in `core/application/navigation`, so focus visibility and remote
  navigability are testable with fake input events.
- Accessibility contract (WCAG AA contrast, visible focus ring, rounded cards, safe-area
  margins) is enforced by UI tokens/tests, not per-screen constants.

## 5. Platform adapters

| Adapter | Implements | Notes |
|---|---|---|
| `platform/webos` | `WindowPort`, `VideoSinkPort`, `AudioSinkPort`, `StoragePort`, capability probe, Bluetooth pairing (webOS < 5), `set_gamepad_exclusive` (webOS 8.3+) | Current prototype already proves the split: SS4S/NDL modules selected by webOS version (`ndl-webos4` vs `ndl-webos5`/esplayer), SDL2-webOS window, no `js0` dependency, raw evdev pads. |
| `platform/tizen` (planned) | media sink (Tizen video/audio), window/lifecycle, storage, input | Reuses core, application, protocol/xbox, transport/webrtc, UI presenters. |
| `platform/android` (planned) | MediaCodec/AudioTrack sinks, activity/window lifecycle, input | Reuses core, application, protocol/xbox, transport/webrtc, UI presenters. |
| `fake` | All ports | Deterministic host tests; no TV, network, or sleep. |

Compatibility rules (already encoded in the prototype, keep them in adapters):

- Discover controllers from sysfs/evdev (name/VID/PID), never assume a fixed event node;
  open event nodes read-only/non-blocking; hotplug rescan.
- Probe webOS version (`/var/run/nyx/os_info.json`) and NDL symbols before selecting the
  media sink; fail over/degrade without crashing.
- `gamepad_exclusive`/`cloudgame_active` is enabled only on webOS 8.3+ while streaming, via
  `WindowPort`; below that it is an explicit no-op.
- Keep all credentials under app-private `conf/` with `0600` and atomic writes; sign-out
  deletes them.

## 6. Mapping the current code to the target

| Current file (`native-app/tv/src/`) | Target layer | Notes |
|---|---|---|
| `cloud_model.{hpp,cpp}` | `adapters/protocol/xbox/catalog_parser` + domain types | Includes `nlohmann/json` and returns `CloudTitle` (wire-shaped). Move JSON parsing/URL rules to protocol adapter and map to `Game`/`Console`/`Session` domain types; keep pure URL/state helpers testable. |
| `input_state.hpp` | `core/domain/input.hpp` | `PadState`/button bits are domain-shaped; rename to `GamepadState`, map `Nexus` → `Guide`, keep detection helper in `input/evdev`. |
| `input_evdev.{hpp,cpp}` | `adapters/input/evdev/` | Implements `InputSourcePort`; sysfs scan and wire-ready normalization stay here. |
| `auth.{hpp,cpp}` | `adapters/protocol/xbox/auth_client` + `AuthPort` | Token persistence goes through `StoragePort`; wire fields stay private to adapter. |
| `catalog.{hpp,cpp}` | `adapters/protocol/xbox/catalog_client` + catalog use case | Merging/deduping/sorting/filtering is application/domain logic over `Game`. |
| `stream.{hpp,cpp}` | `attempt session_client` + `signaling` + application `run_session` | Session REST state machine uses `SessionPort`/`ClockPort`; WebRTC/data channels behind `TransportPort`/`SignalingPort`. |
| `http.{hpp,cpp}` | `adapters/protocol/xbox/http` | Implements `HttpPort`. |
| `rtp_recovery.*`, `audio_decoder.*` | `adapters/transport/webrtc/` | Media feed adapters; Opus decode before `AudioSinkPort`. |
| `ui.{hpp,cpp}`, `screens.*`, `artwork.*`, `i18n.*` | `adapters/ui/sdl/` | Renderer + presenters + theme tokens + procedural art + i18n. |
| `main_webos.cpp` | `app/webos/` | Composition root only: capability probe, wire adapters, main loop, lifecycle. |

## 7. Migration and testing plan

1. **Vocabulary pass (no behavior change):** introduce `core/domain` types (`GameId`,
   `Game`, `Console`, `Session`, `GamePass`, `RecentlyPlayed`, `PlayerProfile`) and mapping
   functions in `adapters/protocol/xbox`; host-test parsing/mapping against existing wire
   fixtures.
2. **Ports + fakes:** define port interfaces and in-memory fakes; port session/catalog
   state rules to use cases with deterministic clock; tests must not touch OS/network.
3. **Split adapters:** move HTTP/WebRTC/auth/catalog/session adapters behind ports; keep
   `main_webos.cpp` as the only file that includes both core and platform headers.
4. **UI presenters/input actions:** expose focus/navigation as semantic actions; test
   Magic Remote/controller paths with fake input events.
5. **New platforms:** add `platform/tizen` or `platform/android` adapters + composition root;
   build with fakes first, then device toolchain.

Guardrails: compile a host target that links core + protocol + fake adapters (no platform
libraries) in CI; a simple include check can reject SDL/NDL/evdev/nlohmann includes from
`core/`. Feature-gate adapter selection per platform so unused media/input code is not
linked into the IPK.
