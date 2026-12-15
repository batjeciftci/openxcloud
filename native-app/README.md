# OpenXCloud — native webOS client

Native C++17 cloud gaming and console-streaming client for LG webOS TVs, forked from
[TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV) (MIT). No Chromium:
libdatachannel WebRTC + SS4S/NDL hardware decode + Opus→PCM audio + SDL2-webOS UI.

- App id: `io.github.batjeciftci.openxcloud` · title: **OpenXCloud** · binary: `bin/xcloud-native`
- Version: `0.1.10` (public pre-release; `1.0.0` is the first stable release)
- Targets: webOS 4.x ARMv7 primary (`55SM8600PLA`, EABI5 soft-float, glibc 2.24,
  `/lib/ld-linux.so.3`); webOS 5+ / 11.2 verified on `LG OLED65G45LW` (32-bit arm,
  `ndl-webos5` modules).
- Protocol mapping is documented below. Legacy Chromium-kiosk and protocol-reference notes
  live with the maintainers' private notes, not in this repository.

## Status

- Host tests: `108 checks, 0 failures` (`tests/run-host-tests.sh`).
- Release IPK: `dist/io.github.batjeciftci.openxcloud_0.1.10_arm.ipk` — 3,795,492 bytes
  (installed 8,523,612 bytes), SHA-256
  `e7464870e5dd931cbb84b08d62126adb3bc89618ffd826928c84141dc1d9efc3`.
- Verified on device (LG OLED65G45LW, webOS 11.2.0): install, device-code sign-in, catalog
  load, cloud stream (720p/60), Remote Play console stream (1080p/60), DualSense evdev
  input, session overlay and background resume.
- Legacy webOS 4.10.2 (LG 55SM8600PLA): cross-build target, but full end-to-end TV
  verification (sign-in, stream, legacy Bluetooth controller manager) is still pending.

## Source layout

| Module | Role |
|---|---|
| `tv/src/cloud_model.{hpp,cpp}` | Pure protocol model: titles/badges/MRU parsing, search/filter matching, waittime/queue/failure text, device-info + `/play` body, session URL resolution, UUID. Host-tested. |
| `tv/src/input_state.hpp` | Pure `PadState`/button bits, deadzone/layout mapping, sysfs name/VID-PID gamepad detection. Host-tested. |
| `tv/src/auth.{hpp,cpp}` | MSA device code + refresh, XBL/XSTS (gssv), cloud offerings (`xgpuweb`, `xgpuwebf2p`), Remote Play `xhome` token, LPT. Atomic token persistence (`$HOME/conf/tokens.json`, 0600, temp+fsync+rename). |
| `tv/src/catalog.{hpp,cpp}` | `/v2/titles` per offering token, merge/dedupe/sort; best-effort `/v1/waittime/{titleId}`; recent titles. |
| `tv/src/stream.{hpp,cpp}` | Cloud session + Remote Play REST state machine, keepalive, DELETE, WebRTC negotiation, data channels, 60 Hz input sender. |
| `tv/src/http.{hpp,cpp}`, `rtp_recovery.*`, `audio_decoder.*` | libcurl HTTPS, RTP NACK/RTX recovery, Opus→PCM with PLC (from xbStreamTV). |
| `tv/src/input_evdev.{hpp,cpp}` | Raw evdev gamepad reader (event nodes only, no `js0`). |
| `tv/src/artwork.*`, `ui.*`, `screens.*`, `i18n.*` | Artwork cache, SDL2 UI rendering, screens/navigation, procedural visuals, translations. |
| `tv/src/main_webos.cpp` | Composition root + adapters: SDL window/events, SS4S/NDL media sink, settings, session overlay, remote/gamepad wiring, legacy Bluetooth2 controller manager. |
| `tv/src/main_host.cpp`, `ui_preview.cpp` | Desktop host builds for protocol work and UI preview (not shipped). |
| `webos/app/` | Manifest and icons staged into the IPK. |

## Building

Requirements: webOS buildroot toolchain (`arm-webos-linux-gnueabi_sdk-buildroot`, unpacked
with `relocate-sdk.sh`; override with `WEBOS_TOOLCHAIN`), CMake ≥ 3.16 + Ninja, Python 3,
deps in `third_party/` (`tools/fetch-deps.sh` + `tools/build-deps.sh webos`).

```sh
# from native-app/
tests/run-host-tests.sh
tools/fetch-deps.sh
tools/build-deps.sh webos
tools/build-webos.sh "$(cat ../VERSION)"
# -> dist/io.github.batjeciftci.openxcloud_<version>_arm.ipk, dist/apps.json, homebrew/apps.json
```

Build notes:

- `cmake/webos-toolchain.cmake` calls `arm-webos-linux-gnueabi-{gcc,g++}.br_real` with an
  explicit `--sysroot`. Third-party libs build with `-O1`/`-O2`, **never `-O3`** (GCC 12
  targeting ARM hangs in `plihandler.cpp` at `-O3`).
- App binary links `-static-libstdc++ -static-libgcc -Wl,--gc-sections
  -Wl,--disable-new-dtags` with DT_RPATH `$ORIGIN/../lib`, so dlopen'd SS4S modules resolve
  bundled libs and the single OpenSSL copy.
- `appinfo.json` `main` is the ELF binary itself (`bin/xcloud-native`), as webOS NDL requires.
- `tools/make-ipk.sh` writes the ar/tar/gzip archive with Python (portable ar members for
  the TV's BusyBox `ar`), preserves executable modes, and ships `conf/` as `root:5000` mode
  `1770`.
- `tools/make-homebrew.sh` writes the webosbrew repository JSON (`{"packages": [...]}` with
  an inline `manifest`, matching `HomebrewRepository.schema`), deriving `ipkUrl` from the
  IPK version's GitHub release tag unless a URL base is passed as the third argument.

Dependency provenance: libdatachannel v0.25.0, SS4S @ `dfba721`, Opus v1.5.2,
webosbrew/SDL-webOS 2.30.12-webos.5, stb, Nayuki qrcodegen v1.8.0; licenses in `licenses/`
and `THIRD_PARTY_NOTICES.md` are staged into the IPK.

## Protocol mapping

### 1. Auth and tokens
- Device code: `POST login.microsoftonline.com/consumers/oauth2/v2.0/devicecode` with public
  client `1f907974-e22b-4810-a9de-d9647380c97e` (override with `XS_CLIENT_ID`), scope
  `xboxlive.signin openid profile offline_access`; QR uses `verification_uri?otc=<code>`.
- Poll token endpoint; `authorization_pending` continues, `slow_down` +5 s, `expired_token`
  restarts; rotated refresh token persisted immediately. Refresh 400/401 clears sign-in.
- XBL user authenticate → XSTS for `http://gssv.xboxlive.com/`.
- Cloud offerings: `xgpuweb` first, then `xgpuwebf2p`; both kept (primary = `xgpuweb`) and
  catalogs merged. Region = default `baseUri`. Remote Play: `xhome` offering login stored in
  `tokens.json` alongside cloud tokens.
- LPT on `ReadyToConnect`: scope
  `service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN`, then
  `POST {sessionPath}/connect {"userToken":"<lpt>"}` (retries up to 3 failures).

### 2. Catalog and cloud sessions
- `GET {base}/v2/titles` per offering token (`Authorization: Bearer <gsToken>`,
  `X-Gssv-Client: XboxComBrowser`); parses `titleId`, `details.productId`, `details.name`
  (fallbacks `productTitle`/`titleName`/`titleId`), badges `GAME PASS`/`FREE`/`OWNED`/
  `EARLY ACCESS`, dedupes and sorts. `/v1/waittime/{titleId}` best-effort.
- Start: `POST {base}/v5/sessions/cloud/play` with browser/xbox.com `X-MS-Device-Info`
  (`clientAppId: www.xbox.com`, `clientAppType: browser`, `clientSdkVersion: 8.5.3`,
  `hw.sdktype: web`, `browser: chrome/119`, `os.name: android|windows`, display 1280×720
  or 1920×1080) and body `titleId`, empty `systemUpdateGroup`/`clientSessionId`/`serverId`,
  empty `fallbackRegionNames`, settings `nanoVersion: V3;WebrtcTransport.dll`,
  `sdkType: web`, `osName`, `locale`, `timezoneOffsetMinutes`, `useIceConnection: false`.
- State polling every 1 s on `{session}/state`: `Provisioning`, `WaitingForResources`
  (queue text), `ReadyToConnect` → LPT → `/connect`, `Provisioned`, `Failed`
  (`errorDetails.code/message`), 404 → expired. Max wait 300 s, cancellable.
- `transferUri` switches the session host; `sessionPath` may be relative or absolute.
- `/configuration` best-effort after `Provisioned`; `keepAlivePulseInSeconds` (clamped
  5–120 s, default 20 s) drives keepalive. `POST {session}/keepalive {}`; 404 or
  `SessionNotActive`/`SessionNotFound` ends the stream. `DELETE {session}` on stop/exit and
  on failed starts.

### 3. Remote Play (xHome console streaming)
- `GET {xhomeBase}/v6/servers/home` lists consoles (`deviceName`, `serverId`, `consoleType`,
  `powerState`).
- `POST {xhomeBase}/v5/sessions/home/play` with `serverId` (empty `titleId`), same
  device-info/settings shape as cloud; keepalive defaults to 30 s. Shares the state machine,
  WebRTC/media pipeline and input path with cloud sessions.

### 4. SDP / ICE / WebRTC
- libdatachannel peer connection with no ICE servers (as reference clients).
- `POST {session}/sdp` with offer, `requestId: "1"`, configuration versions (chat 1/1,
  control 1/3, input 1/9, message 1/1, reliable/unreliable input 9/9, chat config). Handles
  `exchangeResponse` as string/object, direct POST answers, and `GET {session}/sdp` polling.
- Transceivers: audio mid 0 (`sendrecv`, Opus PT 111,
  `minptime=10;useinbandfec=1;stereo=1`), video mid 1 (`recvonly`, H.264 PT 99 `42001f` and
  PT 101 `42e01f`, `level-asymmetry-allowed=1;packetization-mode=1`, `max-fr=30` hint, RTX
  100→99 and 102→101), then data channels `chat`/`chatV1`, `control`/`controlV1`,
  `input`/`1.0`, `message`/`messageV1`.
- Local candidates posted as JSON strings; remote candidates polled via `GET {session}/ice`,
  accepting objects or strings, stripping `a=`, ignoring `end-of-candidates`.
- Media path: `H264RtpDepacketizer` ← `RtpRecovery` (NACK/RTX/in-order release, PLI) ←
  `RtcpReceivingSession`; Opus depacketizer → `AudioDecoder`.

### 5. Data channels and input
- On open: message `Handshake` (`version: messageV1`, random UUID, `cv: "0"`). On
  `HandshakeAck`: control `authorizationRequest`
  (`4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E`), `gamepadChanged` index 0 added, input 15-byte
  `ClientMetadata` (maxTouchPoints 1), and six message envelopes (systemUi config,
  clientappinstallid, orientation, touchinput, device capabilities, dimensions).
- Input reports: 14-byte LE header (`u16 reportType`, `u32 seq`, `f64 steady-clock ms`) then
  payload. A 60 Hz sender thread emits `type 2` (Gamepad) or `type 3` (Metadata+Gamepad)
  even when neutral: Metadata = up to 8 batched frames × 7×u32; Gamepad = count 1 + 23 bytes
  (index 0, `u16 buttons`, `i16 LX/LY/RX/RY` Y up-positive, `u16 LT/RT`, `u32 physicality 1`,
  `u32 virtual physicality 1`). Total 38 bytes without metadata.
- Inbound: `serverInitiatedDisconnect` (`WarningFor*` acknowledged with `TransactionComplete`
  and shown as idle banner; other reasons end session), `ShowMessageDialog` acknowledged
  with `{"Result":0}`; `ServerMetadata` (type 16) and `Vibration` (type 128) parsed/logged
  (no haptic output yet).

### 6. Media
- SS4S/NDL path: video opens on the first IDR/SPS keyframe (hint 1280×720@30/60 or
  1920×1080@30/60 from settings; webOS 5+ auto allows 60 fps, webOS 4 caps at 30), Annex B
  AUs fed with FRAME_START|FRAME_END (+KEYFRAME); decoder failures request a keyframe.
- Opus decoded in software to PCM S16LE 48 kHz stereo and fed to NDL (`appName: XCloudNative`);
  NDL audio backlog trimmed to the configured target (20–100 ms, default 40 ms).
- Output modules shipped: `ndl-webos4`, `ndl-esplayer`, `ndl-webos5`; `ss4s_modules.ini`
  filtered accordingly. SDL2-webOS 2.30.12 Wayland fullscreen window.

### 7. UI and localization
- Sign-in screen: QR (`verification_uri?otc=code`), code cells, expiry countdown, Back exits.
- Home: account card + Cloud games / Consoles / Search tabs, spotlight hero tile, 4×2 cover
  grid with lazy artwork + LRU texture cache, filters (All / Game Pass / Free to play /
  Owned / Recent) and badges, search with on-screen QWERTY keyboard.
- Session screens: connecting/queue status, error retry/back; transparent in-stream overlay
  (menu can open Home/Settings while the stream stays alive in background; video/audio pause
  and resync on next keyframe; Back resumes); Performance HUD (fps, bitrate, decoder errors,
  audio drops, RTP stats).
- Settings (`$HOME/conf/settings.json`): video quality 720p/1080p, frame rate Auto/60/30,
  max bitrate, audio buffer, stream language, Performance HUD, controller layout/deadzone,
  Bluetooth controllers entry on webOS < 5, restore defaults.
- Localization: English default plus nl, tr, fr, de, es, it, pt, pl, ru with English fallback;
  all user-visible strings go through `xs::i18n::tr`. Layouts use theme contrast/focus/radius
  tokens.

### 8. Input and controllers
- Raw evdev adapter scans `/sys/class/input/event*/device/name` plus `id/vendor`/`id/product`
  (DualSense `054c:0ce6`, DualShock 4, Xbox `045e:*`, Switch `057e:*`, 8BitDo, generic),
  opens `/dev/input/eventN` O_RDONLY|O_NONBLOCK (never `js0`), hotplug rescans; ghost/
  power-off slots are filtered and the first physical pad is exported as gamepad 0.
- Mapping: ABS_X/Y/RX/RY normalised via `EVIOCGABS` to ±32767 (Y negated on wire), triggers
  to 0..65535 with digital fallback, D-pad hat/buttons, A/B/X/Y, LB/RB, View/Menu/Nexus,
  LS/RS; `EVIOCGKEY` seeds initial state. Physical pad suppresses remote-as-gamepad fallback.
- Legacy webOS 4 (kernel 4.4) has no `hid-playstation`: DualSense/DS4 HID usages arrive shifted
  via hid-input. When a PlayStation pad exposes `BTN_C` (usage 3), the evdev adapter remaps the
  generic HID layout (Square/Cross/Circle/Triangle -> X/A/B/Y, L1/R1, Create/Options, L3/R3, PS)
  and swaps right-stick/trigger axes so menus use Cross = select and Circle = back.
- TV remote/Magic Remote via SDL-webOS scancodes: D-pad, OK/Green=A, Back/Red=B, Blue=X,
  Yellow=Y, 0=Guide, CH+/CH-=Menu/View; Back/Exit handled by UI.
- Legacy webOS < 5 controller manager (webOS 4): lists paired gamepads via
  `com.webos.service.bluetooth2/device/getStatus`, scans/pairs, connects/disconnects, and
  unpairs with confirmation; Bluetooth operations do not stop a background session.
- webOS 8.3+: parses `webos_release` from `/var/run/nyx/os_info.json`; only ≥8.3 sets
  `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` (`SDL_WEBOS_CLOUDGAME_ACTIVE`) before window creation and
  toggles it with streaming. Never on webOS 4.x.

### 9. Controller prompts
- PlayStation/DualSense/DualShock controllers (detected by evdev name) show PlayStation
  prompt glyphs in menus: Cross = Select, Circle = Back, L1/R1 = Page. Glyphs are drawn
  procedurally (no font dependency), follow the controller-layout A/B/X/Y swap setting,
  and switch back to remote/A-B hints when the TV remote is used.

## Verification performed

- `tests/run-host-tests.sh`: **108 checks, 0 failures** (title/badge/MRU parsing, filters,
  search, waittime/queue/failure text, device info, `/play` body, session URL/`transferUri`,
  UUID, pad detection/state/deadzone/layout, input mapping).
- Cross-build with GCC 12.2 `.br_real`, CMake/Ninja, MinSizeRel; ELF32 ARM EABI5 soft-float,
  glibc ceiling below TV glibc 2.24, RPATH `$ORIGIN/../lib`, bundled libs cover non-system
  `DT_NEEDED` entries.
- IPK: 0.1.8 ARM, `conf/` mode 1770 `root:jailer`, `bin/xcloud-native` 0755, manifest hash/
  size consistent with `homebrew/apps.json`.
- LG OLED65G45LW (webOS 11.2.0): install, sign-in, catalog, cloud stream at 720p60 and
  Remote Play at 1080p60, DualSense evdev input, session overlay/background resume verified.
- Not yet verified: legacy LG 55SM8600PLA (webOS 4.10.2) end-to-end run, including legacy
  Bluetooth scan/pair/connect/unpair and legacy NDL video/audio.

## Open items

- Legacy webOS 4.10 TV end-to-end verification (release exit criterion).
- Crash/error reporting: only local `/tmp/xcloud-native.log`; opt-in anonymous reporter
  requires a proxy or GitHub App (no embedded token).
- `docs/HEXAGONAL.md` directory split is documented but not implemented; code remains in
  `tv/src` with pure semantic modules.
- No TURN server: symmetric/restrictive NAT may block media.
- Rumble/haptics deferred (Vibration parsed/logged only).
- webOS 5+ aarch64 build/NDL v2 HDR path and Tizen/Android adapters are planned, not
  implemented.

## Credits and licence

Forked from [TDGalea/xbStreamTV](https://github.com/TDGalea/xbStreamTV) (MIT, © 2026 TDGalea),
which builds on Greenlight, Moonlight for webOS and xbox-xcloud-player/xal-node protocol
work. MIT licence retained in `LICENSE`; third-party notices and licence texts are bundled
in the IPK under `licenses/`. Not affiliated with or endorsed by Microsoft or LG.
