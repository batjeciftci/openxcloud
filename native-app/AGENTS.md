---
description: Guardrails for native-app changes, compatibility, architecture and validation.
scope: native-app
---
# TL;DR
- Hexagonal ports-and-adapters: `core/{domain,ports,application}` stay pure, `adapters/*` implement ports, `app/webos` is the composition root; dependencies point inward and core never includes adapters. See `docs/HEXAGONAL.md` (`../docs/HEXAGONAL.md`).
- Compatibility first: legacy webOS 4.10 (NDL v1), Remote Play and Cloud, then maximize performance/quality via smart Auto.
- Auto uses static caps from proven device/server capability: 1080p60 21 Mbit/s, opt-in 1440p 30 Mbit/s (wired and Wi-Fi), legacy 720p30 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi; explicit user caps win. Do not hard-pin capable devices to a low fixed ceiling or add client-side adaptive REMB reductions/ramps.
- SOLID/CLEAN/DRY: protocol builders in `adapters/protocol/xbox`, transport in `adapters/transport/webrtc`, webOS media in `adapters/platform/webos`, pure logic in `core`; reuse existing helpers/policies, keep diffs surgical, no new abstraction for one call site.
- Validate both Cloud and Remote Play (xHome) whenever transport, SDP offer or media code changes.
- Checks: `./tests/run-host-tests.sh`; cross-build `./tools/build-webos.sh "$(cat ../VERSION)"`; device behavior requires a real TV.
- Never commit `dist/`, build outputs, generated manifests or version bumps; remove throwaway scripts/binaries.
