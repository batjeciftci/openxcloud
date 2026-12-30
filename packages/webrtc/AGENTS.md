---
description: Guardrails for WebRTC transport, media handler order and REMB gating.
scope: native-app/adapters/transport/webrtc
---
# TL;DR
- Video RTP/RTCP is bounded-enqueued on the libdatachannel receive thread and processed by `RtpReceivePipeline` on its worker in the order `RtpRecovery -> RtcpFeedbackHandler -> depacketizer`; do not reorder without checking pause/RTCP/recovery semantics. Audio raw RTP/RTCP passes through pause-gated `RtcpFeedbackHandler` (48 kHz RRs) before raw audio RTP is handed to the audio media worker, which depacketizes Opus there. Pause drops queued/incoming RTP, resets recovery ordering, resets RTCP tracker baselines, and resets the video depacketizer partial access unit.
- `Track::transportSend` / `DtlsSrtpTransport::sendMedia` is mutex-serialized and safe from worker or caller threads; keep `RtpReceivePipeline` RTCP `incoming` and `requestKeyframe`/`requestBitrate` serialized on the pipeline chain lock.
- Never send RTCP REMB/PLI with SSRC 0 before media arrives (`RtcpFeedbackHandler` learns the remote SSRC from the first RTP packet); gate REMB on actual video RTP (`RtpRecovery` packets/rtx > 0). Keep the REMB cap active once video flows, including handshake/resume sends and 250 ms retries.
- Conservative native bandwidth feedback (AIMD on active 1 s windows) is allowed and wired: observe `RtpRecovery::take_window_metrics()` with `NetworkPolicy`, update the REMB cap and send changes. No evaluation while paused; manual caps are a hard maximum (feedback may lower below them, never above). Do not restore the coarse gap guard, stall hint or `network_trouble` flag.
- Remote Play currently has audio-only/black-screen regressions when offer/REMB differs from last-good `73901ec`; test both Remote Play and Cloud after transport changes.
- No duplicated SDP/network policy logic; call protocol/core helpers. This is the only allowed adapter-to-adapter edge; otherwise depend inward on `core` (see `docs/HEXAGONAL.md`, `../../../../docs/HEXAGONAL.md`).
