# Architecture: hexagonal ports and adapters

OpenXCloud uses a platform-agnostic C++17 core with inward-only dependencies. Shared
platform-agnostic TV shell code lives in `app/tv/`; each platform group (`webos/`, `tizen/`)
supplies adapters, a composition root, toolchain files and assets. Adapters implement
ports; composition roots select adapters and platform behavior. The explicit adapter-to-adapter
edges are `adapters/transport/webrtc -> adapters/protocol/xbox` for wire helpers,
`adapters/protocol/update -> adapters/protocol/xbox` and
`tizen/adapters -> adapters/protocol/xbox` for the Tizen HTTP adapter (native libcurl over
`tizentvwasm` sockets on real TVs, debug-only JS fetch proxy bridge in Chromium E2E), and
`adapters/transport/webrtc` / `webos/adapters` / `tizen/adapters -> adapters/media/timing` for
the shared lock-free debug timing header.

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
   `PlatformPort`, `GamepadBackendPort`, `MediaSinkPort`, `AudioDecoderPort`,
   `DiagnosticsPort`, `SocialPort` and `UpdatePort`. `core/ports/log_port.hpp` owns logging contracts;
   adapters do not include the POSIX logger.
4. **One platform per binary:** platform selection and capability gates stay behind
   `ports::PlatformPort` (`PlatformCapabilities`) and `ports::GamepadBackendPort`, injected by
   the composition root (`webos/main_webos.cpp`; webOS 3.5-4 NDL v1 vs webOS 5+ NDL v2,
   Bluetooth2 vs TV pairing, `cloudgame_active` only on webOS >= 8.3; `tizen/main_tizen.cpp`;
   Tizen 5.5+ modern decoder, 6.5+ exclusive gamepad hint and EMSS media sink). Unused adapters
   are not linked.
5. **Sibling adapter edges:** `transport/webrtc` includes and links `protocol/xbox` for session
   HTTP/wire helpers; `protocol/update` (on Emscripten) and `tizen/adapters` use `protocol/xbox/http.hpp`
   for the Tizen HTTP adapter (native libcurl on real TVs, debug-only E2E proxy fallback);
   `transport/webrtc`, `webos/adapters` and `tizen/adapters` include
   the shared lock-free timing header under `adapters/media/timing`. All other adapters link
   only `xc_core` plus their own dependencies; shared adapters never include a platform group.
6. **UI presenters stay testable:** screens render view models; input adapters emit semantic
   `UiAction`; pure navigation and policy live in `core/application/`.
7. **Shared TV shell is platform-neutral:** `app/tv/` (`xc_tv_shell`) contains the app loop,
   screens and flow state and includes no `webos/`, `tizen/`, SS4S, evdev, remote or platform
   adapter headers. Platform services arrive through injected `PlatformPort` and
   `GamepadBackendPort` references.

```text
app/{tv,host,preview}              shared platform-agnostic TV shell, host tools
webos/{main_webos.cpp,CMakeLists.txt,toolchain.cmake,app/}
        |
        +-- webos/adapters              SS4S/NDL sink, SDL window, probes, Luna/Bluetooth,
        |                               screenshot, webOS PlatformPort, evdev/remote mapping
        +-- webos/adapters/evdev        raw evdev gamepads (GamepadBackendPort)
        +-- webos/adapters/remote       webOS remote/keyboard scancode mapping
        +-- tizen/                      main_tizen.cpp, EMSS sink, Tizen window/gamepad/platform,
        |                               SDL2/SDL 2.0.9 compat, patches and WGT assets
        +-- adapters/protocol/xbox      auth, catalog, artwork, HTTP, wire parsers
        +-- adapters/protocol/update    Homebrew manifest parser and update client
        +-- adapters/transport/webrtc   Stream, RTP recovery, Opus, session adapter
        +-- adapters/media/timing       shared lock-free debug timing counter
        +-- adapters/platform/posix     clock and log ring
        +-- adapters/input/*            controller routing, virtual diagnostics input
        +-- adapters/diagnostics/local  local Unix-socket bridge
        +-- adapters/ui/sdl             renderer, theme, screens, artwork cache, i18n
        +-- adapters/storage/file       atomic 0600 settings/token storage
        +-- adapters/fake               deterministic host-test fakes
                         |
                core/ports -> core/domain + core/application
```

## Production wiring

`native-app/webos/main_webos.cpp` is the webOS composition root. It wires `PosixLog`,
`FileStorage` over `$HOME/conf`, `Auth`/`XboxAuthClient`, `CurlHttpClient`,
`XboxCatalogClient`, `XboxArtworkClient`, `SignInUseCase`, `CatalogUseCase`,
`StreamSessionAdapter`, `SessionUseCase`, `PosixClock`, `SdlWindow`, `AudioDecoder`,
`Ss4sSink`, `WebosPlatformPort`, `EvdevGamepadPort`, the update client and the shared
`app/tv/` `App` loop. Only with debug opt-in it also creates `DebugLogSink`,
`VirtualInputSource` and `LocalDiagnostics`.

| Path | Wiring |
|---|---|
| Auth/profile/sign-out | `SignInUseCase` over `XboxAuthClient : AuthPort`; tokens via `StoragePort` |
| Console restart | `XboxAuthClient : ConsoleControlPort` over `Auth::restart_console` and `xccs.xboxlive.com/commands` |
| Catalog/consoles/wait time | `CatalogUseCase` over `XboxCatalogClient : CatalogPort` |
| Cloud/console session lifecycle | `SessionUseCase` over `SessionPort` on `StreamSessionAdapter`; `Stream` owns signaling, WebRTC, keyframes, adaptive bitrate-cap/keepalive loops and session DELETE |
| Background/PiP | `SessionUseCase` and `TransportPort` flags gate media, RTCP, recovery, adaptive bitrate evaluation and REMB cap sends; `Ss4sSink` gates decode/feed; live PiP moves the NDL plane via `set_display_area` |
| Settings | `FileStorage : StoragePort` and `settings_store` |
| Warm start snapshot | `StartupCacheStore : StoragePort` (`cache/startup.json`, `cache/startup-avatar.bin`); pure validation/decisions in `core/application/startup_cache.*`; loaded/saved off the main thread |
| Platform | `WebosPlatformPort : PlatformPort` wraps `PlatformCapabilities` (webOS release gates), Bluetooth2 list/scan/pair/connect, browser open, screenshot, locale/timezone/link hint/receive buffer, and remote key mapping |
| Window/gamepad hint | `SdlWindow : WindowPort`; `cloudgame_active` only on webOS >= 8.3 while streaming via `PlatformCapabilities::exclusive_gamepad_hint` |
| Media | `webos/adapters/ss4s_media_sink` `Ss4sSink : MediaSinkPort` with `AudioDecoder : AudioDecoderPort`; H.264 to SS4S/NDL, Opus to PCM |
| Artwork | `ArtService` over `XboxArtworkClient : ArtworkPort` and `CurlHttpClient` |
| Updates | `HomebrewUpdateClient : UpdatePort` over the fixed manifest for the installed channel; pure decision in `core/application/update_check.*`; channel page URL only from validated fixed policy; browser launch via `PlatformPort::open_url` |
| Diagnostics | `LocalDiagnostics : DiagnosticsPort` on `$HOME/conf/diagnostics.sock`, debug-only virtual input and capture hooks; full capture via `PlatformPort::capture_full_screen` |
| Input | `EvdevGamepadPort : GamepadBackendPort` (webOS 4.10/5+ raw evdev) and `webos/adapters/remote` through `PlatformPort::map_key` / `map_stream_pad_key` / `is_stream_menu_key`; shell and gamepad routing owned by `app/tv/` |

Known partial boundaries:

- `InputSourcePort` has no production adapter. The shared TV shell consumes
  `GamepadBackendPort` (`EvdevGamepadPort` on webOS) and remote keys through `PlatformPort`;
  only the debug `VirtualInputSource` implements `InputSourcePort`.
- `StreamSessionAdapter` is a partial port bridge. `SessionPort` start/stop,
  `TransportPort` background/PiP flags, `request_keyframe` and `stats_snapshot` are wired;
  signaling/keepalive/connect stubs return success/empty/failure because `Stream` handles
  those internally. `SessionUseCase::negotiate` and `keep_alive` are covered by fakes, not the
  webOS composition root.
- `Stream::set_picture_in_picture` records a flag only; live PiP works through the app loop
  and `Ss4sSink::set_display_area`.
- The debug bridge and diagnostics code are compiled in but inert without debug opt-in.

## CMake target boundaries

Platform target selection defaults to `webos` when cross-compiling and `host` otherwise
(`-DXC_TARGET_PLATFORM=host|webos|tizen`). Shared targets are flattened; webOS and Tizen target
code and packaging live under `native-app/webos/` and `native-app/tizen/`, added via
`add_subdirectory(webos)` / `add_subdirectory(tizen)` only for those targets.
`native-app/webos/app/` keeps the public release manifest/asset path; `native-app/tizen/app/`
holds the Tizen WGT manifest, HTML shell, platform bridge and icon/logo assets.

| Target | Depends on | Notes |
|---|---|---|
| `xc_core` | stdlib | pure domain/application; include path only `core/`; runs boundary check |
| `xc_shared` | `xc_core`, curl, libdatachannel, Opus, Threads | protocol/xbox + protocol/update + transport/webrtc + storage/file + diagnostics/local + input/controller + input/virtual |
| `xc_ui_sdl` | `xc_core`, SDL2 | renderer, screens, artwork, i18n (UI targets) |
| `xc_tv_shell` | `xc_ui_sdl`, `xc_shared`, `xc_core` | platform-agnostic TV shell `app/tv/`; zero platform headers |
| `xc_platform_webos` | `xc_core`, SS4S, SDL2, Threads, dl | webOS sink/window/probes/Luna/Bluetooth/screenshot, `PlatformPort`/`GamepadBackendPort`, evdev and remote mapping |
| `xcloud-native-host` | `xc_shared`, `xc_core`, Threads | desktop protocol client |
| `xcloud-native` | `xc_tv_shell`, `xc_ui_sdl`, `xc_platform_webos`, SS4S, SDL2 | webOS composition root `webos/main_webos.cpp`; ships IPK; static libstdc++/libgcc; RPATH `$ORIGIN/../lib`; preview/debug defines |
| `xc_platform_tizen` | `xc_core`, libdatachannel, OpenSSL/curl/SDL2 ports, Opus | Tizen EMSS sink, SDL window, gamepad/platform ports, pure policy/input/version helpers |
| `xcloud-tizen` | `xc_tv_shell`, `xc_ui_sdl`, `xc_platform_tizen`, `xc_shared`, `xc_core` | Tizen composition root `tizen/main_tizen.cpp`; ships signed `.wgt` with preloaded font, logo and CA bundle |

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
| `cloudgame_active` | `WindowPort::set_gamepad_exclusive(bool)` | `PlatformCapabilities::exclusive_gamepad_hint` -> `webos/adapters/sdl_window`, webOS >= 8.3 only |
| NDL/SS4S modules | `MediaSinkPort`, `AudioDecoderPort` | `webos/adapters/ss4s_media_sink` |
| evdev `eventN`, remote scancodes | `GamepadState`, `UiAction` | `webos/adapters/evdev` via `GamepadBackendPort`; `webos/adapters/remote` via `PlatformPort` |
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
diagnostics redaction/socket/CLI and packaging identity. `tools/check-core-boundaries.sh` rejects
forbidden core includes, platform headers/globals in `app/tv/`, shared-adapter-to-platform
includes and disallowed adapter edges. CMake host, webOS and Tizen cross-builds verify target
boundaries. Device behavior (webOS NDL/SS4S, evdev, Bluetooth2, SDL lifecycle; Tizen EMSS,
remote/Gamepad API, Game Mode) requires TV or container verification and must be reported as
not device-tested otherwise. webOS 3.9.3 is container-verified in Beanjar (install,
diagnostics, deterministic scenarios and NDL v1 video and audio during a live cloud stream);
Tizen 5.5 and 6.5 `.wgt` builds are container-verified with headless Chromium WASM E2E
(`tools/e2e-tizen.sh`); real-TV verification for legacy webOS and Samsung Tizen remains pending.
