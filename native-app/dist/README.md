# Xbox Cloud Native (webOS)

Native **Xbox Cloud Gaming (xCloud)** client for LG webOS TVs, forked from
[TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV) (MIT). C++17, no Chromium:
libdatachannel WebRTC + SS4S/NDL hardware decode + Opus→PCM audio + SDL2-webOS UI.

- App id: `com.xboxcloud.native` · title: **Xbox Cloud Native** · binary: `bin/xcloud-native`
- Target: webOS 4.10 ARMv7 (`55SM8600PLA`, EABI5 soft-float, glibc 2.24, `/lib/ld-linux.so.3`)
- Protocol reference: `../native-proto/docs/PROTOCOL.md` (auth/session/WebRTC/input, citations)
- **Status: cross-built and packaged; untested on TV (TV was offline) and no live xCloud account
  session was run.** All protocol claims below are implementation mappings, not TV-proven facts.

## Deliverables

- `dist/com.xboxcloud.native_0.1.0_arm.ipk` — 3,617,970 bytes (~3.5 MB compressed; 8.2 MB installed)
- `homebrew/apps.json` — webosbrew Homebrew repo manifest (`rootRequired: false`, placeholder
  `ipkUrl` host `https://github.com/batjeciftci/openxcloud/releases/download/v1.0.0/…` to replace when hosting)
- `tools/build-webos.sh`, `tools/stage-app.sh`, `tools/make-ipk.sh`, `tools/make-homebrew.sh`,
  `tools/fetch-deps.sh`, `tools/build-deps.sh`
- `tests/test_cloud_model.cpp` + `tests/run-host-tests.sh` — host unit tests for the pure cloud
  protocol model and input helpers (`69 checks, 0 failures`)
- `README.md`, `LICENSE` (MIT, original copyright retained), `THIRD_PARTY_NOTICES.md`, `licenses/`

Build outputs (local verification):

```text
build/stage/bin/xcloud-native  stripped 2,440,328 bytes
  ELF 32-bit LSB executable, ARM, EABI5, soft-float ABI (0x5000200),
  interpreter /lib/ld-linux.so.3, GNU/Linux 3.10.0, stripped
  DT_RPATH: $ORIGIN/../lib
  NEEDED: libSDL2-2.0.so.0 libssl.so.1.1 libcrypto.so.1.1 libcurl.so.4
          libdl.so.2 libpthread.so.0 libm.so.6 libc.so.6 ld-linux.so.3 librt.so.1
  max GLIBC symbol version: GLIBC_2.7 (target TV has glibc 2.24)
bundled lib/: libSDL2-2.0.so.0, libcurl.so.4, libssl.so.1.1, libcrypto.so.1.1,
  libz.so.1, libatomic.so.1, ss4s-ndl-webos4.so, ss4s-ndl-esplayer.so, ss4s-ndl-webos5.so,
  ss4s_modules.ini
```

The toolchain sysroot ships **OpenSSL 1.1.1 and libcurl 7.87** (not OpenSSL 3/curl 8), so
`tools/stage-app.sh` bundles `libssl.so.1.1`, `libcrypto.so.1.1`, `libcurl.so.4`, `libz.so.1`
and `libatomic.so.1` from the sysroot. libdatachannel and curl share that single OpenSSL copy.

## Building

Requirements: webOS buildroot toolchain at `~/toolchains/arm-webos-linux-gnueabi_sdk-buildroot`
(override with `WEBOS_TOOLCHAIN`), CMake ≥ 3.16 + Ninja, Python 3, deps populated in
`third_party/` (`tools/fetch-deps.sh` + `tools/build-deps.sh webos`).

```sh
tools/build-webos.sh 0.1.0
# -> dist/com.xboxcloud.native_0.1.0_arm.ipk, dist/apps.json, homebrew/apps.json
tests/run-host-tests.sh
```

Build notes:
- `cmake/webos-toolchain.cmake` calls `arm-webos-linux-gnueabi-{gcc,g++}.br_real` with an
  explicit `--sysroot` (the Buildroot wrapper computes a broken sysroot on macOS arm64).
- Third-party libs must be built with `-O1` (or `-O2`), **never `-O3`**: GCC 12 targeting ARM
  hangs in `plihandler.cpp` at `-O3` (`tools/build-deps.sh` enforces
  `CMAKE_CXX_FLAGS_RELEASE="-O1 -DNDEBUG"`).
- App binary is linked with `-static-libstdc++ -static-libgcc -Wl,--gc-sections
  -Wl,--disable-new-dtags` and DT_RPATH `$ORIGIN/../lib` (so dlopen'd SS4S modules resolve
  bundled deps and the single OpenSSL copy).
- `appinfo.json` `main` is the ELF binary itself (`bin/xcloud-native`), as webOS NDL requires.
- `tools/make-ipk.sh` writes the ar/tar/gzip archive with Python (portable on macOS/Linux,
  plain ar member names for the TV's BusyBox `ar`), preserves executable modes, and ships
  `conf/` as `root:5000` mode `1770` for the app's token/settings files.

Dependency provenance (kept from xbStreamTV): libdatachannel v0.25.0, SS4S @ `dfba721`,
Opus v1.5.2, webosbrew/SDL-webOS 2.30.12-webos.5, stb, Nayuki qrcodegen v1.8.0; licenses in
`licenses/` and `THIRD_PARTY_NOTICES.md` are staged into the IPK.

## Architecture (hexagonal intent)

Core/cloud modules contain no SDL, NDL/SS4S, evdev or UI code and keep the cloud logic isolated:

| Module | Role |
|---|---|
| `tv/src/cloud_model.{hpp,cpp}` | Pure protocol model: titles parsing, waittime/queue text, failure text, web device-info + `/play` body, session URL resolution (`sessionPath`/`transferUri`), UUID. Host-tested. |
| `tv/src/input_state.{hpp,cpp}` | Pure `PadState`/button bits and sysfs name/VID-PID gamepad detection. Host-tested. |
| `tv/src/auth.{hpp,cpp}` | MSA device code + refresh, XBL/XSTS (gssv), GSSV offering login (`xgpuweb`, `xgpuwebf2p`), region `baseUri`, LPT. Atomic token persistence (`$HOME/conf/tokens.json`, 0600, temp+fsync+rename). |
| `tv/src/catalog.{hpp,cpp}` | `GET /v2/titles` per offering token, merge/dedupe/sort; best-effort `/v1/waittime/{titleId}`. |
| `tv/src/stream.{hpp,cpp}` | Cloud session REST state machine + keepalive + DELETE, libdatachannel WebRTC negotiation, data-channel handshake, 60 Hz input sender. |
| `tv/src/http.{hpp,cpp}`, `rtp_recovery.*`, `audio_decoder.*` | libcurl HTTPS, RTP NACK/RTX recovery, Opus→PCM with PLC (from xbStreamTV). |
| `tv/src/input_evdev.{hpp,cpp}` | Adapter: raw evdev gamepad reader (event-only nodes, no `js0`). |
| `tv/src/ui.*`, `screens.*` | Adapter: SDL2 UI rendering (text/QR/tiles) as pure layout functions. |
| `tv/src/main_webos.cpp` | Composition root + adapters: SDL window/events, SS4S/NDL media sink, settings, remote/gamepad wiring. |

## xCloud protocol mapping (PROTOCOL.md)

### 1. Auth and token chain (§1.1–1.4)
- Device code: `POST login.microsoftonline.com/consumers/oauth2/v2.0/devicecode` with public
  client `1f907974-e22b-4810-a9de-d9647380c97e`, scope `xboxlive.signin openid profile
  offline_access`; QR uses `verification_uri?otc=<user_code>` (`microsoft.com/link`).
- Poll token endpoint; `authorization_pending` continues, `slow_down` +5 s, `expired_token`
  restarts; rotated `refresh_token` persisted immediately.
- Refresh: `grant_type=refresh_token`; 400/401 clears the sign-in and returns to sign-in UI
  (`SignInRejected`). Sign-out deletes `conf/tokens.json`.
- XBL user authenticate (`d=<msa access token>`) → XSTS for `http://gssv.xboxlive.com/`.
- Offering login: tries `xgpuweb` first (GPU cloud streaming), then `xgpuwebf2p` (F2P/owned cloud
  titles); all successful offerings are kept (primary = `xgpuweb`) and both catalogs are merged.
  Region = first region with `isDefault: true` (else first with `baseUri`); base URI stored and
  used for all GSSV calls.
- LPT: on `ReadyToConnect`, `POST login.live.com/oauth20_token.srf` with
  `scope=service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN`, then
  `POST {sessionPath}/connect {"userToken":"<lpt>"}` (retries up to 3 failures).

### 2. Titles and session (§2.2–2.5, §2.8)
- Catalog: `GET {base}/v2/titles` per offering token with `Authorization: Bearer <gsToken>`,
  `Accept: application/json`, `X-Gssv-Client: XboxComBrowser`, Chrome User-Agent. Parses
  `titleId`, `details.productId`, `details.name` (falls back to `productTitle`/`titleName`/
  `titleId`), dedupes by `titleId`, sorts by name. `/v1/waittime/{titleId}` is best-effort
  (shown as "Estimated wait: ~N min" on the start screen).
- Start: `POST {base}/v5/sessions/cloud/play` with browser/xbox.com `X-MS-Device-Info`
  (`clientAppId: www.xbox.com`, `clientAppType: browser`, `clientSdkVersion: 8.5.3`,
  `hw.sdktype: web`, `browser: chrome/119`, `os.name: android|windows`, display 1280×720 or
  1920×1080, dpi 2) and body: `titleId`, empty `systemUpdateGroup`/`clientSessionId`/`serverId`,
  empty `fallbackRegionNames`, settings `nanoVersion: V3;WebrtcTransport.dll`,
  `sdkType: web`, `osName: android|windows`, `locale`, `timezoneOffsetMinutes`,
  `useIceConnection: false`.
- State polling every 1 s on `{session}/state`: `Provisioning`, `WaitingForResources` (queue
  text from `estimatedAllocationTimeInSeconds`/`estimatedProvisioningTimeInSeconds`/`position`/
  `remainingPlaytimeInSeconds`), `ReadyToConnect` → LPT → `/connect` once, `Provisioned` →
  continue, `Failed` → `errorDetails.code/message` mapped to an error screen, HTTP 404 →
  expired session. Max wait 300 s, cancellable.
- `transferUri` in a state response switches the session host for subsequent calls;
  `sessionPath` may be relative (appended to region base) or absolute (`resolve_session_url`).
- `/configuration` is fetched best-effort after `Provisioned`; `keepAlivePulseInSeconds`
  (clamped 5–120 s, default 20 s) drives keepalive. 404/error does not block streaming.
- Keepalive: `POST {session}/keepalive {}` every configured interval; HTTP 404 or
  `SessionNotActive`/`SessionNotFound` ends the stream. `DELETE {session}` on stop/exit and
  on any failed start that created a session.

### 3. SDP / ICE / WebRTC (§2.6–2.7, §3)
- libdatachannel peer connection with no ICE servers (as all reference clients).
- `POST {session}/sdp` with offer, `requestId: "1"`, and the current configuration block:
  chat 1/1, control 1/3, input 1/9, message 1/1, reliableinput 9/9, unreliableinput 9/9,
  chatConfiguration opus/webm 24 kHz mono clip config. Handles `exchangeResponse` as JSON string
  or object, answers returned directly from POST, and polling `GET {session}/sdp` (500 ms).
- Transceivers in browser order: audio mid 0 (`sendrecv`, Opus PT 111,
  `minptime=10;useinbandfec=1;stereo=1`), video mid 1 (`recvonly`, H.264 PT 99
  `profile-level-id=42001f` and PT 101 `42e01f`, `level-asymmetry-allowed=1;packetization-mode=1`,
  plus `max-fr=30` hint; RTX PT 100→99 and 102→101), then data channels.
- Local candidates posted as `{"candidates":["{\"candidate\":…,\"sdpMid\":\"0\",\"sdpMLineIndex\":0,\"usernameFragment\":…}"]}`;
  remote candidates polled via `GET {session}/ice`, accept arrays of objects or strings,
  strip leading `a=`, ignore `end-of-candidates`. **Teredo expansion is removed** (xHome/console
  specific).
- Audio/Video RTP path unchanged from xbStreamTV: `H264RtpDepacketizer` ← `RtpRecovery`
  (NACK/RTX/in-order release, PLI) ← `RtcpReceivingSession`; Opus depacketizer → `AudioDecoder`.

### 4. Data channels and input (§3.3, §4)
- Channels created in order: `chat`/`chatV1`, `control`/`controlV1`, `input`/`1.0`,
  `message`/`messageV1` (libdatachannel assigns client even SIDs 0/2/4/6).
- On open: message `Handshake` (`version: messageV1`, random UUID, `cv: "0"`). On `HandshakeAck`:
  control `authorizationRequest` (`4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E`), control
  `gamepadChanged` index 0 added, input 15-byte `ClientMetadata` (maxTouchPoints 1), and the six
  message envelopes (systemUi config, clientappinstallid, orientation, touchinput, device
  capabilities, dimensions).
- Input reports: 14-byte LE header (`u16 reportType`, `u32 seq`, `f64 steady-clock ms`) then
  payload. A 60 Hz sender thread emits `type 2` (Gamepad) or `type 3` (Metadata+Gamepad) after
  the handshake even when neutral: Metadata = up to 8 batched frames × 7×u32 (RTP ts, arrival,
  submitted, decoded, rendered, packet time, now); Gamepad = count 1 + 23 bytes (index 0,
  `u16 buttons`, `i16 LX/LY/RX/RY` with wire Y up-positive, `u16 LT/RT`, `u32 physicality 1`,
  `u32 virtual physicality 1`). Total 38 bytes without metadata.
- Inbound: `serverInitiatedDisconnect` — `WarningFor*` acknowledged with `TransactionComplete`
  and shown as idle banner; other reasons end the session; `ShowMessageDialog` acknowledged
  with `{"Result":0}`; `ServerMetadata` (type 16) and `Vibration` (type 128) are parsed and
  logged (no haptic output yet).

### 5. Media (webOS 4 §5)
- Unchanged xbStreamTV NDL path via SS4S: video opened on the first IDR/SPS keyframe
  (`SS4S_VIDEO_H264`, hint 1280×720@30 or 1920×1080@30 per video-quality setting), Annex B AUs
  fed with FRAME_START|FRAME_END (+KEYFRAME); decoder failures request a keyframe.
- Opus decoded in software to PCM S16LE 48 kHz stereo and fed to NDL (`appName: XCloudNative`);
  NDL audio backlog trimmed to the configured target (20–100 ms, default 40 ms) using
  `NDL_DirectAudioCheckBufferSize`.
- Output modules shipped: `ndl-webos4` (selected on webOS 4.x), `ndl-esplayer`, `ndl-webos5`;
  `ss4s_modules.ini` filtered accordingly. SDL2-webOS 2.30.12 Wayland fullscreen transparent
  window + accelerated renderer.

### 6. UI
- Sign-in screen unchanged in structure: QR (`verification_uri?otc=code`), code cells, expiry
  countdown, Back to exit.
- Home: account card (gamertag, avatar, Settings, Sign out with confirmation) + **Cloud games**
  grid (4×2 per page, CH+/CH- paging, focus preserved across 60 s catalog refresh; shows
  "Loading cloud games…" when empty).
- Connecting: busy screen with live status from session state (`Provisioning`, queue detail
  from `WaitingForResources`, `Connecting to cloud session`, configuration/negotiation), title
  name in heading. Errors show actionable title/message with retry/back.
- Settings (`$HOME/conf/settings.json`): maximum bitrate (Auto/20/15/10/8/5 Mbit/s), audio
  buffer (20–100 ms), **video quality 720p (default) / 1080p**.
- In-stream: transparent overlay; Exit opens Resume / End session / Quit; idle warning banner.

### 7. Input
- TV remote / Magic Remote via SDL-webOS keyboard scancodes: D-pad, OK/Green=A, Back/Red=B,
  Blue=X, Yellow=Y, 0=Guide, CH+=Menu, CH-=View (same table as xbStreamTV); Exit is the in-app
  menu. Back/Exit handled in UI; pointer events ignored (no hover UI needed).
- Controllers: `EvdevGamepad` scans `/sys/class/input/event*/device/name` plus `id/vendor` and
  `id/product` (DualSense `054c:0ce6`, DualShock 4, Xbox `045e:*`, Switch `057e:*`, 8BitDo,
  generic names), opens `/dev/input/eventN` O_RDONLY|O_NONBLOCK (never `js0`), and reads
  `struct input_event`. On webOS 4.x this is the event-only pad path; on webOS 5+ it reads the
  OS-paired controller's evdev node (no pairing/HID reimplementation). Hotplug rescan with
  disconnect callback.
- Mapping per PROTOCOL §6: ABS_X/Y and RX/RY normalised from signed or centered 0..255 ranges
  (queried with EVIOCGABS) to ±32767, Y negated for the wire; ABS_Z/RZ scaled 0..65535;
  ABS_HAT0X/Y and BTN_DPAD_* → D-pad bits; BTN_SOUTH/EAST/NORTH/WEST → A/B/Y/X;
  BTN_TL/TR → LB/RB; BTN_SELECT/START/MODE → View/Menu/Nexus; BTN_THUMBL/R → LS/RS;
  BTN_TL2/TR2 as digital trigger fallback. `EVIOCGKEY` seeds initial state.
- When a physical pad is connected it drives gamepad 0 and remote-as-gamepad is suppressed;
  otherwise the remote drives gamepad 0. Rumble values from the input channel are logged only.
- webOS 8.3+ (`cloudgame_active`): capability check parses `webos_release` from
  `/var/run/nyx/os_info.json`; only on ≥8.3 the `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` hint
  (`"SDL_WEBOS_CLOUDGAME_ACTIVE"`) is set before window creation and toggled with the Streaming
  screen. Never called on webOS 4.x.

## Verification performed

- `tests/run-host-tests.sh`: **69 checks, 0 failures** (titles parsing, waittime/queue strings,
  failure mapping, device info, `/play` body, session URL/`transferUri` resolution, UUID,
  gamepad detection, input state).
- Cross-compile + link with GCC 12.2 `.br_real` (explicit sysroot), CMake/Ninja, MinSizeRel:
  succeeds; ELF checks above (`readelf` ELF32 ARM EABI5 soft-float, `/lib/ld-linux.so.3`,
  RPATH `$ORIGIN/../lib`, max GLIBC 2.7, bundled libs cover all non-system NEEDED entries).
- IPK built with Python ar/tar/gzip writer: 44 data entries, `bin/xcloud-native` mode 0755,
  `conf/` mode 1770 root:5000, `control` Architecture `arm`; 3,617,970 bytes
  SHA-256 `f886bae17d4e71f119d95806110ebddd79f826a33ded33eea9bc273c41690aab`.
- **Not tested on TV** (target offline): SDL/NDL playback, controller evdev permissions/events,
  and live xCloud auth/catalog/session/WebRTC were not exercised. The host CLI
  (`xcloud-native-host`) was not built (only webOS deps were built; it needs host
  libdatachannel + libcurl/Opus dev packages).

## Differences from xbStreamTV / open items

- xHome flow (consoles, `/v6/servers/home`, `/v5/sessions/home/play` with `serverId`, Teredo
  candidate expansion, 30 s keepalive) replaced by xCloud; `auth.cpp`/`stream.cpp` retain no
  xHome endpoints.
- Device info uses the web/xbox.com shape (recommended by PROTOCOL §2.1) instead of the native
  Microsoft.GamingApp shape; `osName` switches between `android` (720p tier) and `windows`
  (1080p tier). The 30 fps cap is a SDP `max-fr=30` hint on both H.264 codecs; if xCloud ignores
  it, the NDL webOS 4 path still decodes at the negotiated rate (xbStreamTV proved 1080p60).
- H.264 offer contains Constrained Baseline `42e01f` and Baseline `42001f` (PT 99/101 as
  xbStreamTV/NXCloud); Main/High profiles are not offered, only answered profiles are decoded.
- No TURN credentials/server (same as all reference clients): restrictive/symmetric NAT may fail.
- Cloud `/configuration` payload beyond `keepAlivePulseInSeconds` is treated as optional;
  `clientStreamingConfigOverrides` is not modified (vibration/mouse/keyboard stay off).
- Catalog title names fall back to `titleId` if the API omits `details.name`; catalog is merged
  across `xgpuweb` and `xgpuwebf2p` with `xgpuweb` as primary; no `/v2/titles/mru` row yet.
- `ServerMetadata` dimensions are only logged; NDL area/open hints stay at the configured
  resolution/30 fps. `VideoPreference` control message is not sent.
- Rumble haptics via `/dev/hidraw1` deferred (root-only on webOS 4); vibration reports parsed
  and logged only.
- `cloudgame_active` toggling relies on the bundled SDL hint; runtime behavior on webOS 8.3+/C4
  is unverified (no C4 device tested).
- Public OAuth client ID `1f907974-…` (same as xal-node/Greenlight) is used; distribution may
  require an own Entra public client. Override with `XS_CLIENT_ID` for testing.
- The webOS 5+ NDL v2 / HDR / 60 fps path and aarch64 C4 build are not implemented here; this
  deliverable targets webOS 4.10 ARMv7.
- `homebrew/apps.json` has placeholder `ipkUrl` (`https://github.com/batjeciftci/openxcloud/...`), empty
  `iconUri`/`sourceUrl`; point them at the real hosting location before publishing the repo.

## Credits and licence

Forked from [TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV) (MIT, © 2026 TDGalea),
itself based on Greenlight, Moonlight for webOS and xbox-xcloud-player/xal-node protocol work.
MIT licence retained in `LICENSE`; third-party notices and licence texts are bundled in the IPK
under `licenses/`. Not affiliated with or endorsed by Microsoft or LG.

## Verified on LG OLED65G45LW (webOS 11.2.0, arm64 kernel + 32-bit userland), 2026-12-15
- Installed `com.xboxcloud.native_1.0.0_arm.ipk` from local IPK; launch/foreground/NDL `ndl-webos5` video+audio OK.
- Signed in with device code; catalog loaded **2922 cloud titles**.
- Streamed **It Takes Two** via xCloud: session Provisioned, WebRTC data/message/control channels up,
  NDL decoder `1280x720@60`; measured **300 frames / 5 s = 60 fps**, 0 feed errors, audio 48 kHz PCM no drops.
- **DualSense** connected natively on webOS 11: `/dev/input/event11` opened by app, gamepad connected
  (no js0/fake-proc hack on modern webOS).
- Fixed UI freeze on catalog with long titles (fit_text ellipsis loop) and removed per-frame 2922-title copy.
- Auto 60 fps on webOS 5+ (`g_modern_tv`); webOS 4 remains 30 fps NDL API1.

## 1.3.0 — Xbox-app-inspired UI, Remote Play, search/filters, lazy assets, HUD (2026-12-15)
- **UI/UX**: dark Xbox palette, top tabs (Cloud games / Consoles / Search), focused-game spotlight hero,
  4x2 grid with cover art + badges, account/controller pill, Xbox-style A/B + remote footer prompts.
- **Search**: on-screen QWERTY keyboard (remote/controller D-pad), normalized matching on title ids and
  Store display names, result list with lazy art.
- **Filters & badges**: All / Game Pass / Free to play / Owned chips with counts; badges GAME PASS, FREE,
  OWNED, EARLY ACCESS, parsed from `/v2/titles` details (`programs`, `userSubscriptions`,
  `hasEntitlement`, `isFreeInStore`, `earlyAccessProductIds`).
- **Remote Play (xHome)**: xHome token in auth, console list (`GET v6/servers/home`), console streaming
  (`POST v5/sessions/home/play`), transfer token `/connect`, shared WebRTC/media pipeline. Verified on
  LG OLED65G45LW: Sekobox (Xbox Series S) streamed **1920x1080@60, 60 fps, 0 lost / 0 decode errors**.
- **Settings**: Video quality (720p/1080p), Frame rate (Auto/60/30; capped 30 on webOS 4), Max bitrate,
  Audio buffer, Stream language, Performance HUD, Restore defaults; persisted to conf/settings.json.
  In-stream menu: Resume / Performance HUD / End session / Quit.
- **Performance HUD**: live fps, Mbit/s, decoder frames/errors, audio drops, RTP loss/recovery/NACKs.
- **Lazy assets**: background Store display-catalog metadata batches (12 products) + 3 parallel image
  workers, compact disk metadata cache (`cache/titles.json`), only visible tiles/hero requested, LRU
  texture cache (56 textures). First page 8 covers loaded in ~0.5 s on G4.
- **Controller/remote-first**: physical evdev gamepad navigates UI (A=OK, B=Back, D-pad, LB/RB pages),
  controller/remote pill in header, A/B/Xbox button prompts. webOS 5+ uses TV-native pairing; legacy
  webOS <5 Settings includes **Bluetooth controllers** (in-app scan/pair via bluetooth2 LS2; untested on
  the legacy TV because it was offline).
- **Perf/fixes**: removed per-frame Home copies; parallel art fetch; 87 host checks, 0 failures.
  Final IPK `com.xboxcloud.native_1.3.0_arm.ipk` (3,662,350 B).
