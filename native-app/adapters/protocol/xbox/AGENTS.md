---
description: Guardrails for Xbox and Remote Play wire protocol helpers.
scope: native-app/adapters/protocol/xbox
---
# TL;DR
- Keep endpoints, JSON headers/bodies, SDP offer builders and parsing here; transport consumes them—do not duplicate protocol literals in `stream.cpp`.
- Remote Play compatibility invariants: offer all H264 payloads before RTX (compat m-line `99 101 100 102`).
- Patch `b=AS:` only for an explicit user cap (`options_.max_kbps`), never for Auto/adaptive effective caps.
- Preserve `X-MS-Device-Info`, handshake/authorization messages and endpoint paths byte-for-byte unless fixing a verified regression; add/update parser tests for wire-format changes.
- Implement protocol ports and depend inward on `core` only. See `docs/HEXAGONAL.md` (`../../../../docs/HEXAGONAL.md`).
