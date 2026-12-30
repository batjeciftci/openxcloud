# packages/shell/AGENTS.md

Platform-agnostic TV application shell (`xc_shell`). Zero platform headers (`webos/`,
`tizen/`, `android/`, `ss4s`, `evdev`, `jni.h`); all OS services arrive through
`packages/core/src/ports/`. Enforced by `ci/scripts/check-core-boundaries.sh`.

## Invariants

- **Main thread never blocks**: no synchronous network/file I/O, no mutex held across network
  calls, no blocking worker `.join()`, and no waits depending on main-thread callbacks.
- **Lock discipline**: copy callbacks/snapshots under mutex and invoke outside the lock;
  keep `SessionTeardown` async off the UI thread and quiesce before starting the next session.
- **Focus & D-pad parity**: every screen, modal, and overlay must match D-pad axes to visual
  layout (Up/Down for stacked controls, Left/Right for horizontal), dismiss safely on Back,
  never trap focus, and work across TV remote, gamepad, and touch.
- **Truthful state & account isolation**: never fake live presence/session state; clear
  per-account state, startup cache, and active Cast/stream sessions immediately on sign-out,
  account switch, or auth rejection.
- **Shared overlays**: streaming overlays (`idle_warning`, `controller_disconnected`,
  `stream_menu`) clear with transparent `{0, 0, 0, 0}` so hardware video planes show through.

## Stream and session lifecycle

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Provisioning: launch game/console
    Provisioning --> Connecting: Provisioned / ReadyToConnect
    Provisioning --> Idle: cancel / error
    Connecting --> Streaming: WebRTC + first IDR
    Connecting --> Teardown: cancel / timeout / error
    Streaming --> PiP: minimize to Home/Library
    PiP --> Streaming: restore fullscreen
    Streaming --> Background: app paused
    PiP --> Background: app paused
    Background --> Streaming: resume + IDR resync
    Streaming --> Teardown: stop / sign-out / fatal
    PiP --> Teardown: stop / sign-out / new target
    Teardown --> Idle: async DELETE complete
```
