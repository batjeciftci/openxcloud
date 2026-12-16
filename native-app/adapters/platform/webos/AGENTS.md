---
description: Guardrails for webOS NDL media sink and platform adapters.
scope: native-app/adapters/platform/webos
---
# TL;DR
- webOS 4.10 NDL v1 (720p30, PCM audio) and webOS 5+/11.2 NDL v2 (up to 1080p60) are both first-class; never regress legacy.
- SS4S audio: `SS4S_AUDIO_FEED_NOT_READY`/`OVERFLOW` are transient while the combined NDL pipeline loads (video must open first); only `SS4S_AUDIO_FEED_ERROR` counts as feed error; increment `audio_fed_` only on `OK`. Log enums via `static_cast<int>` (custom formatter treats enums as 0).
- Serialize NDL calls; keep audio buffer target bounded; close/reset decoder state on stream end; no core-style pure logic hidden here beyond hardware adaptation.
- Implement platform/media ports and depend inward on `core` only. See `docs/HEXAGONAL.md` (`../../../../docs/HEXAGONAL.md`).
