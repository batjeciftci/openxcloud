# Local diagnostics and preview bridge

The diagnostics bridge is an opt-in, local-only development adapter. Release builds never
start it unless debug is enabled with `conf/debug` or `XS_DEBUG=1`. Without that opt-in no
socket, listener, thread or ring buffer is created.

## Boundary and resources

- `DiagnosticsPort` in `core/ports/diagnostics_port.hpp` exposes sanitized state/log events
  only; core never sees sockets or files.
- `adapters/diagnostics/local/` implements a mode-0600 Unix socket at
  `$HOME/conf/diagnostics.sock`. It never binds TCP or LAN.
- `adapters/input/virtual/` implements the debug-only virtual `InputSourcePort`; actions are
  drained through the normal input path.
- `adapters/platform/webos/webos_screenshot.*` optionally calls webOS `executeOneShot` for
  full TV/NDL composite captures.
- Redaction and semantic action validation live in `core/application/diagnostics_redaction.*`
  and `core/application/ui_automation.*`.

Hard limits:

- No shell, file write, HTTP, token read or account query command exists.
- `act` accepts only the semantic action allow list.
- Tokens, auth/device codes, emails, gamertags/account fields, private IPs, MAC/Bluetooth
  addresses, serials, session IDs, URL query strings and long opaque tokens are redacted
  before leaving the process.
- Resources: 512-record log ring (2048-byte max message), 8 socket clients, 8192-byte request
  frames and 16 queued requests. Oversized frames return `frame_too_large` and close the
  client.
- One exclusive lease allows one driver at a time; accepted actions are limited to one per
  120 ms; `panic` drops queued input, releases the lease and stops the active session.

## Enable and connect

Create `conf/debug` in the installed app's `conf/` directory (do not create `conf/` itself on
a TV) and restart the app, or launch with `XS_DEBUG=1`. The log reports:

```text
[diag] Local diagnostics bridge ready at <path> (0600 Unix socket)
```

Forward that TV-side socket with OpenSSH Unix-socket forwarding:

```sh
mkdir -p .local
REMOTE_SOCK=/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud/conf/diagnostics.sock
# Preview install uses io.github.batjeciftci.openxcloud.preview instead.
ssh -N -L "$PWD/.local/tv-diag.sock:$REMOTE_SOCK" tv
```

The CLI defaults to `.local/tv-diag.sock`; override with `--socket` or `XC_DIAG_SOCKET`.

## Host CLI

Run from `native-app/`:

```sh
tools/xc-diag ping
tools/xc-diag state
tools/xc-diag state --out .local/diag/state.json
tools/xc-diag logs --since 0 --limit 100
tools/xc-diag logs --level error --tag auth --grep sign
tools/xc-diag marker checkpoint-1 --detail "home loaded"
tools/xc-diag screenshot --mode ui --name home
tools/xc-diag screenshot --mode full --name settings-tv-composite
tools/xc-diag lock --owner worker-a --ttl 30
tools/xc-diag unlock --lease TOKEN
tools/xc-diag panic
tools/xc-diag resume
```

`xc-diag` refuses to write outside the git-ignored `.local/` directory. `screenshot` writes
PNG for UI readback (converting the app's 32-bit BMP while preserving alpha) or PNG bytes from
the webOS capture service for `--mode full`; a `.bmp` path keeps the raw readback.

`state` includes sanitized fields:

- `screen`: `signin`, `busy`, `home`, `library`, `consoles`, `settings`, `pair`, `streaming`,
  `error`; `modal`: `none`, `home_quit`, `guide`, `profile`, `profile_sign_out`,
  `settings_sign_out`, `settings_restore_defaults`, update dialogs, pair/stream dialogs.
  `loading` is true while Busy or while a warm-start cached Home is refreshing in the
  background.
- `focus`: `{path, kind, id, label}` for header, cards, filters, search/keyboard, rows,
  categories, menu/dialog buttons. Header paths are `<screen>/header/<id>`; Library paths use
  `library/search/...`, `library/filters/filter:<slug>`, `library/grid/title:<gameId>`.
- `actions`: visible semantic IDs and focused/selected flags (`nav:*`, `title:*`,
  `console:*`, `featured:*`, `filter:*`, `guide:*`, `profile:*`, `category:*`, `setting:*`,
  `key:*`, `pair:*`, `menu:*`, `dialog:*`, `action:*`). Only viewport Library cards and the
  active Settings category are listed.
- `settings` values, `update` fields (`auto_check`, dialog/checking/latest/toast state),
  `stream` flags and RTP/audio/queue stats (`video_queue_overflows`, `video_queue_oversize`,
  `audio_queue_drops`, `resync_dropped_frames`, `resync_keyframe_requests` for actual wire
  sends, `resync_keyframe_request_attempts` for resync generation attempts including
  rate-limited/deferred ones), `input`, `signin` waiting state (never the
  device code, URI or QR data), `search` query/result/scroll state, `pair` and `device`.
  `stream.background` reflects the paused media gate; `stream.pip_live` and
  `stream.pip_paused` distinguish live PiP from the paused fallback.

Allowed `act` actions:

- `up`, `down`, `left`, `right`, `confirm`, `back`, `menu`, `exit`, `page_up`, `page_down`:
  semantic remote actions; during streaming they go through the virtual gamepad path.
- `tab` (`cloud`, `consoles`, `settings`, `library`) and `filter` (`recent`, `all`,
  `game_pass`, `cloud`, `free_to_play`, `owned`): legacy navigation/destination helpers.
- `pointer_move` and `pointer_click` with logical 1920x1080 `x`/`y`: pointer hover/click
  through the same logical hit-testing path as Magic Remote input.

Unknown fields, actions, values or out-of-bounds pointer coordinates are rejected before
queueing. Input changes state only through the app loop's normal handlers.

Waits poll host-side state with a timeout:

```sh
tools/xc-diag wait-state screen=home modal=none --timeout 10
tools/xc-diag wait-state stream.pip=true focus.kind=title --timeout 15
tools/xc-diag wait-screen settings --timeout 10
tools/xc-diag wait-idle --timeout 10
```

Dotted paths address JSON fields; scalar values compare as text. Exit code `2` means timeout
or validation error.

Leases expire after TTL (1 to 300 s, default 30 s). Actions require the matching `--lease
TOKEN` while held. `panic` clears queued input, releases the lease, latches rejection of
further actions and ends the active stream/busy job; `resume` clears the latch.

## Scenarios

`tools/xc-diag-scenario FILE` or `xc-diag scenario FILE` runs a JSON scenario under one lease:

```json
{
  "name": "home-settings",
  "timeout": 20,
  "steps": [
    {"wait_screen": "home", "timeout": 30},
    {"wait_idle": true},
    {"checkpoint": "01-home"},
    {"act": "tab", "value": "settings"},
    {"wait_screen": "settings"},
    {"act": "down"},
    {"screenshot": "02-settings-rows"},
    {"act": "back"},
    {"wait_screen": "home"}
  ]
}
```

Steps: `wait_screen`, `wait_state`, `wait_idle`, `act`, `sleep`, `marker`, `screenshot`,
`checkpoint`. Checkpoints write `state.json`, `logs.json`, `screenshot.png` and
`screenshot.json` under `.local/diagnostics/<scenario>/checkpoints/<label>/`, or
`screenshot-error.txt` when capture is refused. Example scenarios are in
`native-app/tools/diagnostics/scenarios/`. Labels are sanitized and path traversal is rejected.
On failure the tool writes `error.json` and sends `panic` unless `"panic_on_fail": false`.

## Wire protocol

Newline-delimited JSON over the Unix socket, one response per request. Frames over 8192 bytes
return `frame_too_large` and close the connection. Responses are
`{"id":<id>,"ok":true,...}` or `{"id":<id>,"ok":false,"error":"...","message":"..."}`.

| Command | Fields | Result |
|---|---|---|
| `ping` | none | `pong`, `protocol` |
| `state` / `ui op=state` | none | sanitized `state` |
| `logs` | `since`, `limit` 1..200, `level`, `tag`, `grep` | `logs`, `next`, `latest` |
| `marker` | `name` <=128, optional `detail` <=1024 | `seq` |
| `screenshot` / `ui op=screenshot` | `mode`: `ui` or `full` | `image`: mode, mime, dimensions, size, base64, note |
| `act` / `ui op=act` | `action`, optional `value`/`x`/`y`/`lease` | queued semantic action |
| `lock` | optional `owner`, `ttl_ms` | lease token |
| `unlock` | `lease` | release lease |
| `panic` | none | clear input/lease, latch actions, stop session |
| `resume` | none | clear panic latch |

## Screenshots and preview policy

- **Authoritative and reference captures** come from a live TV with real catalog, library,
  console and game data, PII removed or masked. **Host fixture renders** from
  `tools/render-ui-preview.sh`, `app/preview/ui_preview.cpp` and `tools/preview/fixtures/` are
  development smoke/layout checks only and must not be published as final references.
- Raw captures stay in git-ignored `.local/`; copy only audited, compressed images into
  `docs/`. Record TV model, webOS version, build/app id, capture mode and date, and review
  metadata/logs for PII before publication.
- **UI mode** captures the SDL renderer right before `SDL_RenderPresent` as 32-bit RGBA/BMP
  with alpha. It excludes the NDL hardware video plane, so game video is absent and PiP
  video holes stay transparent. Do not present UI readback as gameplay proof.
- **Full mode** is refused on sign-in (device code/QR), Home, Library, Consoles (account
  chip/avatar), pairing (device addresses) and whenever a raw log panel is visible. Settings
  and Streaming without logs are allowed. It calls `executeOneShot` with
  `SCREEN_WITH_SOURCE_VIDEO` (`luna://com.webos.service.tv.capture/executeOneShot`, then
  `com.webos.service.capture`); availability depends on TV/firmware/HDCP. If unavailable,
  report that limitation and never fake or edit video frames.
- **UI capture refusals:** sign-in, pairing and visible log overlays are refused in every
  build. Release UI readback masks the account chip/header on Home, Library, Consoles and
  Settings (plus open Guide/Profile) and records `account chip masked`.
- **Preview builds** compile placeholder profile text (`Player#1234`, `Alex Example`) and
  console names (`Living Room`, `Bedroom`, `Studio`) while retaining the real avatar URL and
  signed-in catalog/session access. Preview readback leaves the placeholder identity
  unmasked and records `preview placeholder text identity unmasked (avatar retained)`.
  Publication still requires masking or replacing personal avatar photos; preview is not a
  PII exemption.
- **Preview installs** use app id `io.github.batjeciftci.openxcloud.preview` and separate
  `$HOME/conf`. Preview builds may be published only through the preview channel manifest,
  never into release manifests or release assets. Release IDs, manifests and data stay
  untouched.
- Mask or replace: gamertags, display/real names, emails, Microsoft account IDs, tokens,
  auth/device codes, session IDs, serials, private IPv4/IPv6 addresses, MAC/Bluetooth
  addresses, personal console names and personal avatar photos. Real catalog art/titles are
  allowed after audit; use a neutral avatar unless retention is approved.
- Game titles, cover art, console UI and gameplay captures are third-party material for
  nominative reference and UI demonstration only. Never use game logos or artwork as project
  branding or in paid marketing without permission. Include attribution and the project
  disclaimer. Full-TV composite captures must be real hardware captures; never fabricate,
  substitute or edit game frames.

## Verification

Host tests cover redaction, sanitization, log ring/query, JSON framing and limits,
BMP/PNG/base64 helpers, action validation, lease/rate limits, Unix-socket round trips, CLI
waits, refusal to write outside `.local/` and scenario checkpoints:

```sh
cd native-app && ./tests/run-host-tests.sh
```
