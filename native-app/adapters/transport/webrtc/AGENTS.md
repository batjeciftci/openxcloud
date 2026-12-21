---
description: Guardrails for WebRTC transport, media handler order and REMB gating.
scope: native-app/adapters/transport/webrtc
---
# TL;DR
- Incoming media handler chain runs last-to-first: `PausedMediaGate -> RtcpReceivingSession -> RtpRecovery -> depacketizer`; do not reorder without checking pause/RTCP/recovery semantics.
- Never send RTCP REMB/PLI with SSRC 0 before media arrives (`RtcpReceivingSession::mSsrc` is set by the first RTP/RTCP SR); gate REMB on actual video RTP (`RtpRecovery` packets/rtx > 0). Keep the static REMB cap active once video flows.
- Remote Play currently has audio-only/black-screen regressions when offer/REMB differs from last-good `73901ec`; test both Remote Play and Cloud after transport changes.
- No duplicated SDP/network policy logic; call protocol/core helpers. This is the only allowed adapter-to-adapter edge; otherwise depend inward on `core` (see `docs/HEXAGONAL.md`, `../../../../docs/HEXAGONAL.md`).
