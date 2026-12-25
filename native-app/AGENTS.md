---
description: Guardrails for native-app changes, compatibility, architecture and validation.
scope: native-app
---
# TL;DR
- Hexagonal ports-and-adapters: `core/{domain,ports,application}` stay pure, `adapters/*` implement shared ports, `app/tv` is the platform-agnostic TV shell, `webos/` is the webOS composition root + platform adapters; dependencies point inward and core never includes adapters. See `docs/HEXAGONAL.md` (`../docs/HEXAGONAL.md`).
- Compatibility first: legacy webOS 4.10 (NDL v1), Remote Play and Cloud, then maximize performance/quality via smart Auto.
- Auto uses conservative native bandwidth feedback from proven device/server capability: 1080p60 ceilings 21 Mbit/s (Wi-Fi starts at 12), opt-in 1440p 30 Mbit/s (Wi-Fi starts at 15), legacy 720p30 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi. One-second active windows cut 10% on loss and 15% on delivery gaps and ramp slowly on clean windows; manual caps are a hard maximum (feedback may lower below a manual cap but never above it, floor clamped to the cap). Do not hard-pin capable devices to a low fixed ceiling or restore the coarse gap guard, stall hint or `network_trouble` flag.
- SOLID/CLEAN/DRY: protocol builders in `adapters/protocol/xbox`, transport in `adapters/transport/webrtc`, webOS media/adapters in `webos/adapters`, shared TV shell in `app/tv` (no platform headers), pure logic in `core`; reuse existing helpers/policies, keep diffs surgical, no new abstraction for one call site.
- Validate both Cloud and Remote Play (xHome) whenever transport, SDP offer or media code changes.
- Checks: `./tests/run-host-tests.sh`; cross-build `./tools/build-webos.sh "$(cat ../VERSION)"`; device behavior requires a real TV.
- Never commit `dist/`, build outputs, generated manifests or version bumps; remove throwaway scripts/binaries.
