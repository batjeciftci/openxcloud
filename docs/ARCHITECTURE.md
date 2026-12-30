# Architecture

OpenXCloud is a single pure C++17 native engine arranged in a flat hexagonal layout. All
dependencies point inward toward `packages/core/`; platform composition roots live under
`platforms/` and select OS adapters at build time.

## Dependency DAG

```mermaid
flowchart TD
    webos["platforms/webos"] --> shell["packages/shell"]
    tizen["platforms/tizen"] --> shell
    android["platforms/android"] --> shell
    host["platforms/host"] --> shell
    shell --> ui["packages/ui"]
    shell --> webrtc["packages/webrtc"]
    shell --> cast["packages/cast"]
    shell --> companion["packages/companion"]
    shell --> storage["packages/storage"]
    webrtc --> xbox["packages/xbox"]
    ui --> core["packages/core"]
    xbox --> core
    cast --> core
    companion --> core
    storage --> core
```

## Flat repository map

| Directory | CMake targets | Responsibility |
|---|---|---|
| `packages/core/` | `xc_core` | Pure C++17 domain types, port interfaces, and deterministic application policy (zero OS/SDL/JSON/threads/clocks) |
| `packages/xbox/` | `xc_xbox` | Xbox/xHome OAuth, XSTS/LPT, catalog/console parsers, HTTP client, SDP/ICE/control wire builders |
| `packages/webrtc/` | `xc_webrtc_core`, `xc_audio_decoder`, `xc_webrtc` | `libdatachannel` stream, RTP recovery, RTCP RR/REMB/PLI feedback, Opus decode, session teardown |
| `packages/cast/` | `xc_cast_proto`, `xc_cast` | Pure C++17 CASTV2 TLS sender, `_googlecast._tcp` mDNS, split-signaling, Route B LAN UDP + Route A fallback (Android Phone/Tablet only) |
| `packages/companion/` | `xc_companion` | X25519/HMAC-SHA256 wireless phone controller LAN service and 44-byte UDP input |
| `packages/storage/` | `xc_storage`, `xc_diagnostics`, `xc_input` | Atomic 0600 settings/token/cache files, Tizen-safe `atomic64`, opt-in Unix-socket `LocalDiagnostics`, shared input routing |
| `packages/ui/` | `xc_i18n`, `xc_artwork`, `xc_ui` | SDL2 renderer, theme tokens, screens, artwork cache (22-texture cap), 10-language i18n |
| `packages/shell/` | `xc_shell` | Platform-agnostic TV app loop, navigation, session/PiP orchestration (zero platform headers) |
| `platforms/webos/` | `xc_platform_webos`, `xcloud-native` | LG webOS 3.5-11.x ARMv7 root, SS4S/NDL sink, raw evdev, Luna/Bluetooth2, `.ipk` assets |
| `platforms/tizen/` | `xc_platform_tizen`, `xcloud-tizen` | Samsung Tizen 5.5+ WASM root, EMSS sink, WebGL/Gamepad/Platform ports, `.wgt` assets |
| `platforms/android/` | `xc_platform_android`, `libmain.so` | Android / Android TV API 21-36 root, `AMediaCodec` + AAudio/SDL2 sink, JNI/Java shell, `.apk` assets |
| `platforms/cast-receiver/` | static web | CAF v3 ES2018 Web Receiver staged to GitHub Pages for Cast App ID `771890A5` |
| `platforms/host/` | `xcloud-native-host` | Desktop protocol CLI and deterministic SDL2 UI preview renderer (`ui_preview.cpp`) |
| `e2e/` | host / container | Tizen & Android E2E, Cast receiver E2E, deterministic UI preview (`e2e/preview/`), local TV diagnostics CLI (`e2e/diagnostics/xc-diag`) |
| `release/scripts/` | packaging | `build-{webos,tizen,android}.sh`, `make-ipk.sh`, `make-homebrew.sh`, `prepare-release.sh` |
| `ci/` | gates & patches | `check-core-boundaries.sh`, `check-hygiene.sh`, `ci-route.py`, `check-tizen-js-es2018.py`, shared `libdatachannel`/`libjuice` patches, Podman workbenches |

## Naming, determinism, and mechanical gates

- **Concrete names**: files and modules are named for their domain concept; never `utils`,
  `helpers`, `common`, or `misc`.
- **Inward boundaries**: `ci/scripts/check-core-boundaries.sh` (`make boundaries`) fails if
  `packages/core/src/` includes OS/third-party headers or wire literals, if
  `packages/shell/src/` includes platform headers/globals, if any `packages/*/src/` includes
  `platforms/*`, or if platforms include each other.
- **Mechanical hygiene**: `ci/scripts/check-hygiene.sh` (`make boundaries`) enforces zero
  U+2014 em dashes, zero `nlohmann::json::value()` in `cast`/`companion`, zero 64-bit
  `std::atomic` or `thread_local` in Tizen-linked code, zero `dlclose()` in Android code,
  and zero AI `Co-Authored-By` trailers.
- **Determinism**: pure policies take explicit `now_ms` / `RandomPort` inputs; host C++ tests
  (`make test`) and UI preview renders (`make preview`) run offline and produce repeatable
  outputs (identical PNG SHA-256 hashes across consecutive `make preview` runs).

For wire-to-domain mappings and core invariants, see [HEXAGONAL.md](HEXAGONAL.md). For
cross-platform OS, media, audio, and packaging contracts, see
[PLATFORM_CONTRACTS.md](PLATFORM_CONTRACTS.md).
