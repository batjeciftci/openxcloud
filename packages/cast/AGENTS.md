# packages/cast/AGENTS.md

Pure C++17 native Google Cast (CASTV2) sender (`xc_cast_proto`, `xc_cast`), compiled only on
Android Phone/Tablet (`XC_ENABLE_GOOGLE_CAST=1`; compiled out with 0-byte impact on webOS and
Tizen).

## Invariants

- **Zero tokens leave the phone**: Xbox OAuth/XSTS/LPT tokens stay on the phone. The phone
  runs Xbox signaling (`/play`, `/state`, `/sdp`, `/ice`) and sends only SDP/ICE/config to
  the Cast receiver (`split-signaling`).
- **Lock order & non-blocking callbacks**: `lifecycle_mutex_` -> `mutex_` ->
  `local_peer_mutex_` / `ctx_mutex_` / `http_mutex_` (with `AtomicCastPad::mutex_` leaf-only);
  never invoke UI or platform callbacks, TLS I/O, or `thread::join()` while holding a mutex.
- **No `nlohmann::json::value()`**: use explicit type-checked JSON helpers (enforced by
  `ci/scripts/check-hygiene.sh`). Never log peer certificate CN, serial, or private IPs.
- **Dual-route input**: prefer Route B (`local_udp`: `libdatachannel` 20-byte LE LAN UDP
  input + `xbox_rumble` feedback); automatically fall back to Route A (Cast JSON over TLS)
  after 2.5 s if Route B cannot connect (e.g. AP isolation).
- **Discovery lock hygiene**: request `MulticastLock` strictly during active `_googlecast._tcp`
  mDNS scans in the foreground; release before streaming.

## Split-signaling and dual-route input

```mermaid
sequenceDiagram
    participant Phone as Phone (xc_cast)
    participant Xbox as Xbox Cloud / xHome
    participant Recv as Cast Receiver (CAF v3)
    Phone->>Xbox: Auth + /play + poll /state (tokens stay on phone)
    Phone->>Recv: CASTV2 TLS launch + session config (no tokens)
    Recv->>Phone: Cast WebRTC Offer SDP + ICE
    Phone->>Xbox: POST /sdp + /ice (relay only)
    Xbox-->>Phone: Answer SDP + ICE
    Phone->>Recv: Answer SDP + ICE
    Xbox-->>Recv: Direct WebRTC H.264 + Opus media
    Phone->>Recv: Route B: 20B LE LAN UDP input (or Route A Cast JSON after 2.5s)
    Recv-->>Phone: xbox_rumble feedback
```
