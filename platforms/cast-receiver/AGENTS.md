# platforms/cast-receiver/AGENTS.md

Static CAF v3 Web Receiver staged to GitHub Pages (`_site/cast-receiver/`) for Cast App ID
`771890A5`. Verified by `e2e/cast/test_cast_receiver_e2e.py`.

## Invariants

- **CAF v3 init order**: call `context.start(options)` **before**
  `context.addCustomMessageListener(NAMESPACE, ...)` or CAF drops early custom messages on
  Chromecast/Nest Hub firmware.
- **ES2018 syntax only**: no optional chaining (`?.`), nullish coalescing (`??`), logical
  assignment, `replaceAll`, or `structuredClone` (older Cast Chromium builds fail to parse).
- **Zero secrets**: never request, store, or log Microsoft/Xbox tokens; receive only SDP,
  ICE, and non-sensitive stream config from the phone.
- **Dual-route input**: accept Route B (`local_udp`) 20-byte LE input frames and Route A
  Cast JSON input seamlessly; forward `xbox_rumble` back to the sender.
