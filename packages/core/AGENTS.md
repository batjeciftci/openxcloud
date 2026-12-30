---
description: Guardrails for native-app core domain, ports and application logic.
scope: native-app/core
---
# TL;DR
- Pure, host-testable `core/{domain,ports,application}` only; dependencies point inward, never into `adapters` or `app`. See `docs/HEXAGONAL.md` (`../../docs/HEXAGONAL.md`).
- No SDL, `ss4s`, `rtc/`, curl, POSIX/network/OS headers or wire names; `tools/check-core-boundaries.sh` enforces it.
- Put capability/auto/network policy and HUD formatting here; no duplicated math in adapters.
- Deterministic tests with injected clocks/timestamps; no sleeps, threads or wall-clock calls.
