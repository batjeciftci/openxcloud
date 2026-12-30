# OpenXCloud protocol and runtime notes

For repository layout, build targets, and CMake boundaries, see
[ARCHITECTURE.md](ARCHITECTURE.md). For cross-platform OS, media, audio, and packaging
invariants, see [PLATFORM_CONTRACTS.md](PLATFORM_CONTRACTS.md). For versioning, preview
channels, and Homebrew releases, see [SEMVER.md](SEMVER.md).

## Build and workbench commands (repo root)

```sh
make doctor                                            # toolchain + third_party/install-host
make check                                             # boundaries + C++ host tests + Python suites
make test-san                                          # ASan+UBSan and TSan concurrency/protocol suites
make preview                                           # deterministic 1080p + 720p host UI previews

ci/scripts/fetch-deps.sh                               # fetch third-party sources (pass "android" for Android)
ci/scripts/build-deps.sh host                          # build deps: host | webos | tizen | android
release/scripts/build-webos.sh "$(cat VERSION)"        # LG webOS ARMv7 IPK (or --preview)
release/scripts/build-tizen.sh "$(cat VERSION)"        # Samsung Tizen 5.5+ signed WASM .wgt
release/scripts/build-android.sh "$(cat VERSION)" --all-variants  # Android universal 3-ABI .apk
e2e/tizen/e2e-tizen.sh --all-versions --assert-only    # containerized Tizen 5.5 & 6.5 E2E
e2e/android/e2e-android.sh --assert-only               # containerized KVM Android TV E2E
ci/scripts/containers.sh <service> <action>            # Podman workbench (host, tv, tizen-*, android-*)
```

Android tagged releases (`.github/workflows/release.yml`) require all four signing secrets
(`ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASS`, `ANDROID_KEY_ALIAS`,
`ANDROID_KEY_PASS`) so in-place upgrades stay consistent; when unset, `release.yml` skips
attaching the APK while webOS and Tizen still publish.

## Protocol notes

### Auth and tokens (`packages/xbox/`)

- Microsoft OAuth Device Code flow at
  `login.microsoftonline.com/consumers/oauth2/v2.0/devicecode` (public client
  `1f907974-e22b-4810-a9de-d9647380c97e`, override `XS_CLIENT_ID`). Handles
  `authorization_pending`, `slow_down` (+5 s), and `expired_token`. Rotated refresh tokens
  persist atomically in `conf/tokens.json` (0600, temp + fsync + rename).
- Authenticates XBL/XSTS for `http://gssv.xboxlive.com/`, merging `xgpuweb` and `xgpuwebf2p`
  offerings; Remote Play uses `xhome`. Optional **Bypass region lock** sends a fixed country
  IP in `X-Forwarded-For` strictly on the two cloud offering login requests (never XSTS,
  xHome, profile, catalog, artwork, or update requests); default `Off` sends no header.
- Long Play Token on `ReadyToConnect`: scope
  `service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN`, then
  `POST {session}/connect {"userToken":"<lpt>"}`.

### Catalog and sessions (`packages/xbox/`, `packages/shell/`)

- `GET {base}/v2/titles` per offering (`Authorization: Bearer`, `X-Gssv-Client:
  XboxComBrowser`). Deduplicates, merges explicit cloud flags and `userPrograms` access,
  sorts, and fetches best-effort wait times.
- Cloud start: `POST {base}/v5/sessions/cloud/play` (`android` 720p, `windows` 1080p,
  opt-in `tizen` 1080p HQ). Remote Play start: `POST {xhomeBase}/v5/sessions/home/play`
  with `serverId` from `GET {xhomeBase}/v6/servers/home`.
- Polls `{session}/state` every 1 s (cancellable, 300 s max); follows `transferUri`, reads
  keepalive interval from `/configuration`, sends `POST {session}/keepalive`, and issues
  async `DELETE {session}` on stop/exit/failure. One active session at a time.

### WebRTC, media, and input (`packages/webrtc/`, `packages/core/`)

- `libdatachannel` WebRTC with public STUN (Google/Cloudflare). Offers H.264 PT 99/101/103
  plus RTX pairs (compat m-line `99 101 100 102` for Remote Play); V2
  `unreliableinput`/`reliableinput` channels (max version 10) are offered only when
  `/configuration` advertises `inputConfiguration.useUnreliableInput`, otherwise ordered
  `input` (max version 8).
- Remote Play appends `/configuration` `offeringSettings.serverDetails` addresses, expands
  Teredo candidates to embedded IPv4, and sends post-authorization `VideoPreference` and
  `userRequestedResolutionUpdate`.
- Media workers run off the DTLS/SCTP receive thread behind `BoundedMediaQueue` (8 video
  frames / 4 MiB, 32 audio packets / 256 KiB). Decoder opens on first IDR and never reopens
  for client-side latency catch-up.
- Adaptive bitrate (AIMD over active 1 s windows): 1080p60 ceiling 21 Mbit/s (Wi-Fi starts
  12), opt-in 1440p 30 Mbit/s (Wi-Fi starts 15), legacy 720p30 15 Mbit/s wired / 12 Wi-Fi.
  Cuts 10% on loss (>= 4 packets and 2%), cuts 15% on gaps (> 100 ms max or > 40 ms p95),
  ramps 10% after 3 clean windows toward ceiling (4 Mbit/s floor; 6 Mbit/s on 1080p60/1440p).
  Explicit manual caps are a hard maximum and also patch `b=AS:`; Auto sends REMB only.
- Input uses Chromium joydev center/flat stick math (default deadzone Off; optional 4/8/15%),
  500 ms unchanged keepalives, and backpressure-aware coalescing preserving discrete button
  edges.

### UI and localization (`packages/ui/`)

- 10 languages (`en`, `nl`, `tr`, `fr`, `de`, `es`, `it`, `pt`, `pl`, `ru`) via
  `xs::i18n::tr("English source")`.
- Settings persist atomically to `conf/settings.json`; update checks are notify-only from
  fixed channel URLs (`docs/SEMVER.md`).

Dependency provenance: `libdatachannel` v0.25.0, SS4S @ `dfba721`, Opus v1.5.2,
`webosbrew/SDL-webOS` 2.30.12-webos.5, `stb`, Nayuki `qrcodegen` v1.8.0, Mozilla CA bundle
(MPL-2.0). Full notices live in [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) and
`licenses/`.
