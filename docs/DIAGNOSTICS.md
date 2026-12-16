# Local diagnostics and preview bridge

OpenXCloud keeps **0% telemetry** and **100% privacy** in release builds. The diagnostics bridge is an
opt-in, local-only development adapter for bug fixing, hardware verification, worker reviews and
screenshot capture. It starts no remote server, makes no external connection, has no backend, and is
compiled in but inert unless explicitly enabled with the existing developer opt-in:

- `XS_DEBUG=1` environment variable, or
- `conf/debug` file in the app directory.

Without that opt-in, no socket, thread, ring buffer or hook is created; the release app loop only
checks null bridge pointers and has no user-visible UI changes.

## Architecture and security boundary

| Piece | Location | Role |
|---|---|---|
| `DiagnosticsPort` | `core/ports/diagnostics_port.hpp` | Domain-facing sanitized snapshot/event/log sink. Core never sees sockets, files or platforms. |
| Redaction and action validation | `core/application/diagnostics_redaction.*`, `core/application/ui_automation.*` | Pure C++17 redactor, semantic action allow-list, exclusive lease and action rate limiter. |
| Local adapter | `adapters/diagnostics/local/` | Unix domain socket server, bounded log ring, line framing, commands, leases, rate limiting, panic. |
| Virtual input adapter | `adapters/input/virtual/` | Dev-only `InputSourcePort` queue drained by the app loop through the production input path. |
| webOS composite capture | `adapters/platform/webos/webos_screenshot.*` | Optional `executeOneShot` call for full TV/NDL composite screenshots; no external network. |
| Composition root | `app/webos/main_webos.cpp` | Wires the bridge and virtual input only when `debug` is enabled; masks/refuses sensitive UI screenshots. |

Hard rules:

- **Local access only.** The bridge listens on an `AF_UNIX` stream socket at
  `$HOME/conf/diagnostics.sock` with mode `0600`. It never binds TCP, LAN or Wi-Fi interfaces, so no
  dev token or password is needed on the socket. The directory is app-private (`$HOME` is the app
  directory on webOS, where `conf/` is shipped `root:jailer`).
- **No input injection in release.** Virtual input is created only in the debug composition root and
  only reachable over the local socket. It is cleaned up when the app exits.
- **No arbitrary commands.** `act` accepts a strict allow-list of semantic UI actions. There is no
  shell, eval, file write, HTTP request, token read or account query command.
- **Redaction before exposing.** Tokens, bearer/basic credentials, auth/device codes, emails,
  gamertag/account fields, private IPv4/IPv6 addresses, MAC/Bluetooth addresses, serial-like and
  account/session identifiers, URL query strings and long opaque tokens are redacted before log
  records or snapshots leave the process. Snapshot state never contains the profile gamertag,
  display/real name, avatar, tokens, device code, QR URL or session identifiers.
- **Bounded memory.** Enabled bridge resources are a 512-record log ring (2048-byte max message),
  at most 8 socket clients, 8192-byte request frames, 16 queued main-thread requests and a 64-event
  virtual input queue. Oversized frames are rejected with `frame_too_large` and the client is closed.
- **One driver at a time.** A lease serializes workers; accepted actions are rate limited to one per
  120 ms; `panic` drops queued input, releases the lease and stops the active session.

## Enable on the dev TV

The app is normally launched by webOS. Two ways to opt in:

1. Create the marker file `conf/debug` in the installed app's `conf/` directory (the same directory
   that holds `settings.json`; never create `conf/` itself on a TV), then restart the app.
2. Launch the binary manually with `XS_DEBUG=1`.

The debug log line `[diag] Local diagnostics bridge ready at <path> (0600 Unix socket)` reports the
exact socket path (it is also written to `/tmp/xcloud-native.log` when stderr is redirected by
webOS). If the socket cannot be created (for example `conf/` is missing), the app logs a warning
and continues normally.

### SSH tunnel from the host

Forward the TV-side Unix socket to a local socket under the git-ignored `.local/` directory with
OpenSSH's Unix-socket forwarding (`ssh -L local_socket:remote_socket`):

```sh
# Run from the repository/worktree root on the host (OpenSSH >= 6.7).
mkdir -p .local
REMOTE_SOCK=/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud/conf/diagnostics.sock
ssh -N -L "$PWD/.local/tv-diag.sock:$REMOTE_SOCK" tv
```

Use the path printed by the debug log for `REMOTE_SOCK` (it depends on the app install location and
webOS version). Keep this tunnel open in a separate terminal while running the CLI. The CLI defaults
to `.local/tv-diag.sock`; override it with `--socket PATH` or `XC_DIAG_SOCKET`. No TCP port is
opened on the TV.

## Host CLI

`native-app/tools/xc-diag` is a Python 3 standard-library CLI. Run it from `native-app/` (as
`tools/xc-diag`) or from the repository root (`native-app/tools/xc-diag`); it locates the repository's
git-ignored `.local/` directory from its own path. Every artifact it writes must stay inside that
`.local/` directory; paths outside `.local/` are refused with `artifact_path`. Pass `--socket` or set
`XC_DIAG_SOCKET` to use a different local forwarded Unix socket.

Run from `native-app/`:

```sh
tools/xc-diag ping
tools/xc-diag state                            # sanitized snapshot JSON on stdout
tools/xc-diag state --out .local/diag/state.json
tools/xc-diag logs --since 0 --limit 100       # sanitized structured logs (query/filter/diff)
tools/xc-diag logs --level error --tag auth --grep sign
tools/xc-diag marker checkpoint-1 --detail "home loaded"
tools/xc-diag screenshot --mode ui --name home # .local/diagnostics/home.png (account chip masked)
tools/xc-diag screenshot --mode full --name settings-tv-composite
tools/xc-diag screenshot --out .local/diag/foo.png
```

`xc-diag screenshot` converts the app's 32-bit BMP UI readback to PNG (preserving alpha) by default;
a `.bmp` output path writes the raw readback. `--mode full` returns the webOS PNG bytes unchanged
when the platform capture service is available.

### Semantic UI contract

`state` / `ui state` returns the current sanitized state:

- `screen`: `signin`, `busy`, `home`, `settings`, `search`, `pair`, `streaming`, `error`.
- `modal`: `none`, `home_quit`, `settings_sign_out`, `settings_restore_defaults`, `pair_unpair`,
  `stream_end_session`, `stream_quit_app`.
- `idle`, `busy`, `loading`, `busy_title`, `busy_detail`, `has_error`, error fields.
- `focus`: `{path, kind, id, label}` for tabs, search field, filters, title grid, console card or
  grid, settings row, search key/result, pair row, stream menu, dialog button, etc.
- `actions`: visible semantic actions with stable IDs and labels (`tab:*`, `filter:*`,
  `search:open`, `title:<gameId>`, `console:<n>`, `setting:<slug>`, `key:<KEY>`,
  `result:<gameId>`, `pair:*`, `menu:*`, `dialog:*`, `action:*`), plus selected/focused booleans.
- `settings`: all setting indices and visible values (resolution, fps, bitrate, codec, audio buffer,
  locale, cloud region, IPv6, HUD, logs, controller layout/deadzone).
- `stream`: active/streaming/menu/PiP live/paused/background/cloud/item/region/dimensions/codec/
  cap, and `stats` (video frames/bytes/keyframes/audio packets, decoded/errors, dropped audio,
  RTP packets/lost/recovered/nacks/PLIs). `background` reflects the session background flag that
  gates paused media/RTCP/REMB/adaptive work while Stream's keepalive continues; `pip_live` is live
  NDL PiP and `pip_paused` is the paused fallback after an NDL resize failure.
- `input`: capabilities list, physical gamepad presence/name, pointer state, virtual input pending
  count.
- `signin`: waiting/code_ready/seconds_left/error only. The device code, verification URI and QR
  contents are never included.
- `search`, `pair`, `device` summaries.

`act` / `ui act` accepts only this allow-list:

| Action | Extra fields | Behavior |
|---|---|---|
| `up`, `down`, `left`, `right`, `confirm`, `back`, `menu`, `exit`, `page_up`, `page_down` | none | Remote semantic action; in UI screens goes through `on_key`; while streaming with the menu closed goes through the production virtual gamepad path (a minimum-hold tap); `menu`/`exit` opens the stream menu. |
| `tab` | `value`: `cloud`, `consoles`, `settings` | Clicks the drawn tab hit target through the production pointer path. |
| `filter` | `value`: `recent`, `all`, `game_pass`, `free_to_play`, `owned` | Clicks the drawn filter hit target through the production pointer path. |
| `pointer_move` | `x`, `y` in logical 1920x1080 canvas | Synthetic Magic Remote/mouse hover move through `set_pointer_logical`. |
| `pointer_click` | `x`, `y` in logical 1920x1080 canvas | Pointer move + `hit_at` + `dispatch_pointer`, the same path as a remote click. |

Unknown actions, unknown/missing fields, bad tab/filter values, out-of-bounds or missing pointer
coordinates are rejected before input is queued. Unknown top-level request fields are rejected too.
Input is never applied by mutating app state directly: `adapters/input/virtual` implements
`InputSourcePort` and the app drains it in `tick()` next to the SDL/remote and evdev paths.

### Wait primitives

Waits poll `state` on the host with a hard timeout and do not block the TV:

```sh
tools/xc-diag wait-state screen=home modal=none --timeout 10
tools/xc-diag wait-state stream.pip=true focus.kind=title --timeout 15
tools/xc-diag wait-screen settings --timeout 10
tools/xc-diag wait-screen streaming --require-no-modal --timeout 45
tools/xc-diag wait-idle --timeout 10
```

Key paths use dot notation into `state` (`stream.pip`, `focus.id`, `input.pending_virtual`, list
indices are numeric). Values compare against JSON scalars as text (`true`, `false`, `null`, numbers,
strings). Aliases with underscores (`wait_state`, `wait_screen`, `wait_idle`) are accepted. Exit code
`2` means timeout or validation error; the last observed screen/focus is included in stderr.

### Leases, rate limiting and panic

- `tools/xc-diag lock --owner worker-a --ttl 30` returns a lease token. While a lease is active,
  `act` must carry the matching `--lease TOKEN`; acts without a lease get `lease_busy` and stale
  tokens get `lease_invalid`. Leases expire after the TTL (clamped to 1..300 s, default 30 s), so a
  crashed worker cannot hold the TV forever. `unlock --lease TOKEN` releases it early.
- Accepted actions are globally rate limited to one per 120 ms; rejected calls return
  `rate_limited` with `retry_ms`. Invalid actions and bad validation happen before the limiter
  consumes a slot.
- `tools/xc-diag panic` clears the bounded virtual input queue, releases any lease, sets a panic
  latch (further `act` calls return `panic_active` until `resume`), and on the app main thread
  releases pressed buttons, cancels a busy startup or ends an active streaming session and returns
  Home. `resume` clears the latch.

### Scenarios and checkpoints

`tools/xc-diag-scenario` (or `xc-diag scenario FILE`) runs a deterministic JSON scenario. It takes
the exclusive lease for the whole run, executes steps in order, and releases the lease at the end.
On error or interrupt it writes `error.json` under the scenario directory and, unless
`"panic_on_fail": false`, sends `panic` to stop the session and queued input.

Scenario file:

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
    {"wait_state": {"focus.id": "setting:frame_rate"}},
    {"screenshot": "02-settings-rows"},
    {"act": "back"},
    {"wait_screen": "home"}
  ]
}
```

Supported steps: `wait_screen`, `wait_state`, `wait_idle`, `act` (plus `value`/`x`/`y`), `sleep`,
`marker`, `screenshot` (UI or full), and `checkpoint`. Each `checkpoint` writes a directory under
`.local/diagnostics/<scenario>/checkpoints/<label>/` containing:

- `state.json` - sanitized state snapshot at the settled checkpoint,
- `logs.json` - sanitized bounded log query,
- `screenshot.png` - UI screenshot when the screen allows capture,
- `screenshot.json` - screenshot metadata/note,
- or `screenshot-error.txt` when capture is intentionally refused (for example sign-in or a visible
  log overlay).

Step labels/names are sanitized and path traversal is rejected. Example scenarios live in
`native-app/tools/diagnostics/scenarios/` (`home-settings.json`, `consoles-browse.json`,
`streaming-menu.json`). The repository's `.local/` directory is git-ignored; never move captured
artifacts into tracked files.

## Screenshots and preview policy

Two capture paths exist:

1. **UI-only readback (`--mode ui`)** reads the SDL renderer right before `SDL_RenderPresent` as
   32-bit RGBA/BMP and preserves alpha. The NDL hardware video plane is not part of the SDL
   renderer, so on webOS the live game video will not appear in this capture. In PiP mode the
   transparent rounded video hole is intentional and stays alpha 0 in the BMP/PNG; flattening it
   for a published image shows a dark rectangle where the hardware plane sits.
2. **Full TV/NDL composite (`--mode full`)** asks the webOS screenshot service for
   `executeOneShot` with method `SCREEN_WITH_SOURCE_VIDEO` (trying
   `luna://com.webos.service.tv.capture/executeOneShot`, then
   `luna://com.webos.service.capture/executeOneShot`). Availability depends on TV model/firmware;
   when unavailable the bridge returns a clear capture error and does not fake a composite. When it
   succeeds, the service writes a PNG (UI plus source video plane where supported) which the bridge
   reads and returns over the local socket.

Privacy rules for screenshots:

- UI readback masks the Home account chip (avatar/gamertag/display name area) before encoding.
- UI screenshots are refused on the sign-in screen (device code/QR are credentials), on the
  controller pairing screen (device addresses), and whenever a raw on-screen log panel is visible
  (use the sanitized `logs` command or disable the log overlay). This is enforced by the app, not
  just the CLI.
- Full composite capture is raw TV pixels and is refused on the sign-in screen, Home (account
  chip), controller pairing and whenever a raw log panel is visible; the CLI `--mode full`
  example above uses Settings so it is allowed. Use it only on the local dev TV with the
  test/dev profile, review it, and crop/redact account identifiers before keeping or sharing it.
  Never commit account screenshots or publish them in issues/PRs.
- The CLI refuses to write outside `.local/`; `--mode full` output still needs human review before
  sharing. Never use real personal account data for marketing material.

### Marketing screenshots versus live hardware verification

- **Primary for reproducible marketing/preview images:** the deterministic host renderer
  `native-app/tools/render-ui-preview.sh` and `app/preview/ui_preview.cpp` with seeded/demo data.
  Do not replace these with live-account screenshots; see `UI_PREVIEW.md`.
- **Live bridge use:** hardware verification of things fixtures cannot prove (NDL video plane,
  codec negotiation, PiP overlay/plane resize, real input/focus/dialog transitions, device bug
  repros), using public game metadata/art with no personal account information and appropriate
  notices.

## Worker/QA real-device workflow

1. Use a dedicated test/dev profile on the local dev TV (signed-in test account if real catalog or
   streams are needed). Never print, persist or publish tokens, emails, gamertags, private IPs or
   account screenshots.
2. Enable debug (`conf/debug` or `XS_DEBUG=1`) and launch the app; confirm the `[diag]` log line
   reports the socket path.
3. Open the SSH Unix-socket tunnel from the host (see above) to `.local/tv-diag.sock`.
4. From `native-app/`, run `tools/xc-diag ping` and `tools/xc-diag state`, then run a scenario or individual actions.
   Wait for `wait-idle`/`wait-screen`; check `state` focus/actions/modal, then take checkpoints.
5. Inspect artifacts under `.local/diagnostics/<scenario>/`. Keep real stream/session checks on the
   local dev TV; state what was verified (TV model, webOS version, stream/PiP/codec) and what was
   not device-tested.
6. If a worker crashes or a flow stalls, run `tools/xc-diag panic`; it releases the lease and ends
   the active session.

## Wire protocol (for reviewers and custom clients)

Newline-delimited JSON over the Unix socket; one JSON request per line, one JSON response per line.
Request frames larger than 8192 bytes are rejected (`frame_too_large`) and the connection is closed.
Responses are `{"id":<id>,"ok":true,...}` or `{"id":<id>,"ok":false,"error":"...","message":"..."}`.

| Command | Fields | Result |
|---|---|---|
| `ping` | none | `pong`, `protocol` |
| `state` or `ui` `op=state` | none | `state` snapshot |
| `logs` | `since`, `limit` (1..200), `level`, `tag`, `grep` | `logs` array, `next` cursor, `latest` seq |
| `marker` | `name` (1..128), optional `detail` (<=1024) | `seq` in the sanitized log ring |
| `screenshot` or `ui` `op=screenshot` | `mode`: `ui` or `full` | `image`: mode, mime, dimensions, size, base64 bytes, note |
| `act` or `ui` `op=act` | `action`, optional `value`/`x`/`y`/`lease` | validated queued action |
| `lock` | optional `owner`, `ttl_ms` | exclusive lease token, clamped TTL |
| `unlock` | `lease` | releases matching lease |
| `panic` | none | clears input/lease, latches actions, stops active session |
| `resume` | none | clears the panic latch |

## Tests

Host tests cover only the high-risk pure pieces and local adapter boundaries:

- `native-app/tests/test_diagnostics.cpp`: redaction of tokens/codes/emails/logins/IPs/MACs/query
  secrets/long tokens, state sanitization, bounded log ring/truncation/query filters, JSON
  framing/escapes/limits, BMP/PNG/base64 helpers, semantic action validation/bounds, lease
  transitions/expiry, rate limiter, and a real Unix-socket server round trip (framing, rejection,
  redaction, state/screenshot/act/lock/panic and timeout bounds).
- `native-app/tests/test_diagnostics_cli.py`: mock-bridge tests for wait success/timeout bounds,
  wait-idle, act field framing/allow-list normalization, lock/unlock/panic/resume commands,
  refusal to write outside `.local/`, and scenario lease/checkpoint artifact creation.

Run them with the normal host suite:

```sh
cd native-app && ./tests/run-host-tests.sh
```
