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
- `webos/adapters/webos_screenshot.*` (via `PlatformPort::capture_full_screen`) optionally
  calls webOS `executeOneShot` for full TV/NDL composite captures.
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

Steps: `wait_screen` (optional `modal` or `no_modal`), `wait_state`, `wait_idle`, `act`,
`expect`, `log_contains`, `log_absent`, `sleep`, `marker`, `screenshot`, `checkpoint`.
In full screenshot mode checkpoints write `state.json`, `logs.json`, `screenshot.png` and
`screenshot.json` under `<out-dir>/checkpoints/<label>/` (default
`.local/diagnostics/<scenario>/`), or `screenshot-error.txt` when capture is refused or
times out after retries. In assertion-only mode (`--no-screenshots`/`--assert-only`)
checkpoints write only `state.json` and `logs.json` and never request a screenshot, so no
screenshot artifacts or `screenshot-error.txt` are produced. Labels are sanitized and path
traversal is rejected. On failure the tool writes `error.json` and sends `panic` unless
`"panic_on_fail": false`. Scenario top-level fields may also include `description`, `live`,
`live_reason` and `tags`; `live: true` marks scenarios that need external services and the
Beanjar harness skips them for `--all`.

### Assertions

`expect` (alias `assert`) reads the sanitized state once and fails immediately (exit nonzero,
`error.json` code `assertion`) when any expectation does not match. A scalar value means exact
equality; an object applies one or more `eq`, `ne`, `gt`, `ge`, `lt`, `le` or `exists`
operators to a dotted state path:

```json
{
  "expect": {
    "screen": "home",
    "modal": {"ne": "settings"},
    "focus.path": {"exists": true},
    "stream.stats.video_queue_overflows": {"le": 0},
    "stream.stats.keyframes": {"gt": 10}
  }
}
```

- `eq`/`ne` compare scalar values as text (`true`/`false`, numbers, strings); `gt`/`ge`/`lt`/`le`
  require numeric state values and numeric operands. Booleans are not numbers.
- `exists` takes a boolean. Paths must exist for all operators except `exists: false`.
- Every mismatch is reported in one message with path, expected operator/value and actual
  value or `missing`; assertions do not poll or sleep.

Log-ring assertions use the same sanitized `logs` command (`grep` matches message or tag,
`level` is exact, `tag` is exact, `since` returns records with `seq > since`). When `since`
is omitted, the assertion starts at the scenario's baseline (the ring's `latest` sequence
after the lock is acquired), so pre-existing ring entries cannot satisfy `log_contains` or
fail `log_absent`; pass an explicit `since` (including `0`) to inspect older entries:

```json
{"log_contains": "bridge ready"}
{"log_contains": {"grep": "slow frame", "level": "warn", "tag": "ui", "since": 1}, "timeout": 2}
{"log_absent": {"level": "error", "grep": "diag.invalid_action"}}
```

- `log_contains` needs `grep` (string shorthand or object field). It fails immediately by
  default; an explicit step `"timeout"` polls until the log appears or the bound expires.
- `log_absent` needs at least one of `grep`, `level` or `tag` and is checked immediately;
  it fails with the matching sequence numbers/levels/tags/messages.
- Both paginate the ring (up to 200 records per query) so assertions see more than one page.
- Full-mode checkpoint and screenshot requests retry up to three times on a bridge timeout
  before recording `screenshot-error.txt`; explicit capture refusals fail immediately.
  Assertion-only mode sends no screenshot requests and records no `screenshot-error.txt`.
- Scenario runs default to full evidence with screenshots. Pass `--no-screenshots`
  (`--assert-only`) to skip checkpoint/screenshot capture, base64 transfer and BMP-to-PNG
  conversion: checkpoints still wait idle and write `state.json`/`logs.json`, assertions and
  log checks still run, and explicit screenshot steps are skipped without bridge screenshot
  requests. Pass `--screenshots` to force full capture explicitly.
- On a step failure after the lease is acquired, the runner writes `failure-state.json` and
  `failure-logs.json` (with `-error.txt` notes when capture fails) alongside `error.json`;
  it does not capture a failure screenshot unless a scenario explicitly requests one.
- Scenario `act` steps are paced at the bridge's 120 ms minimum interval (tracking the last
  accepted action) and safely retry `rate_limited` with the server's `retry_ms` before
  advancing, so back-to-back actions keep order without relying on sleeps in the scenario.
- A scenario panics only when it successfully acquired its own lease. If `lock` fails
  (`lease_busy`, connection or validation failure), no `panic` is sent and no lease is
  unlocked; after an owned-lease `panic`, the released lease is not unlocked again.

Every bundled scenario validates without connecting to a bridge:

```sh
tools/xc-diag scenario tools/diagnostics/scenarios/app-sweep.json --validate
tools/xc-diag scenario tools/diagnostics/scenarios/app-sweep.json --dry-run
tools/xc-diag-scenario --validate tools/diagnostics/scenarios/home-settings.json
```

`--validate`/`--dry-run` parses the JSON and checks top-level metadata, step shapes and step
fields, action names and pointer bounds, assertion operators and log filters. It exits `2` on
schema errors and never opens a socket or acquires a lease.

## Beanjar E2E harness

`tools/e2e-beanjar.sh` drives the preview app
(`io.github.batjeciftci.openxcloud.preview`) in the warm Beanjar TV container from
`tools/containers.sh`. It reuses `XC_TV_STATE` (default repo `.local/beanjar`), never resets
VM state or tokens/settings, and writes all artifacts under git-ignored `.local/e2e/<run>/`.
Firmware is needed only when creating a new VM (`XC_FIRMWARE=/path/fw.epk` or a firmware
argument to `up`).

```sh
cd native-app
# Cold or warm (not --fast): boot VM if needed, build/install if asked, enable debug, launch, run.
XC_FIRMWARE=/path/firmware.epk tools/e2e-beanjar.sh up
tools/e2e-beanjar.sh --build --all

# Fast loop once the VM is up and the app is installed/debug-ready: no reboot/build/install.
tools/e2e-beanjar.sh --fast --all
tools/e2e-beanjar.sh --fast --scenario app-sweep
tools/e2e-beanjar.sh smoke
```

Commands: `run` (default), `up [FIRMWARE]`, `build`, `install`, `enable-debug`,
`disable-debug`, `launch`, `status`, `down`, `smoke` (implies `--smoke --fast`).
Options: `--fast`, `--scenario FILE`
(repeatable; path or file name under `tools/diagnostics/scenarios/`), `--all`, `--smoke`,
`--include-live`, `--ipk PATH`, `--build`, `--no-install`, `--screenshots`,
`--no-screenshots`/`--assert-only`, `--keep-debug`, `--keep-vm` (default), `--stop-vm`,
`--ready-timeout N` (default 45), `--run-name NAME`.

Behavior:

- **Fast path (`--fast`)**: requires the TV container and Beanjar `tv1` to be running and the
  preview app installed; skips VM boot, IPK build and install. It starts the persistent relay;
  when `xc-diag ping` already succeeds it skips enabling `conf/debug` and launching. Fast runs
  default to `--no-screenshots`/assertion-only scenarios (no checkpoint or final screenshot
  capture/transfer); pass `--screenshots` with `--fast` for full evidence. If the bridge is not
  live it creates `conf/debug` only inside the existing preview `conf/` directory (never
  `mkdir conf`) and relaunches the preview app.
  When the container is running but `tv1` is stopped, `tools/containers.sh tv up` reads
  `beanjar show tv1 --json` (`state` values `Running`, `Off`, `Starting`, `Stopping`), starts
  `tv1` when off, and waits for it without resetting VM state or firmware.
- **Warm/cold (default)**: boots `tv1` via `tools/containers.sh tv up` when needed, builds
  when `--build` is passed, installs `--ipk` or the newest
  `dist/io.github.batjeciftci.openxcloud.preview_*_arm.ipk` (reusing an already installed app
  when no IPK exists), then enables debug and launches only if the bridge is not already
  answering. Warm/cold runs capture screenshots by default; `--no-screenshots`/`--assert-only`
  skips them. Before any VM call, `run` and `install` select and verify IPK control, package
  and app metadata to target only `io.github.batjeciftci.openxcloud.preview` with the preview
  title and matching versions, and reject absolute/`..` tar member paths, so a release IPK, a
  renamed package, malformed JSON, non-object metadata or traversal member is refused without
  starting or touching the VM. Installing never removes or recreates `conf/`, tokens or
  settings.
- **Scenarios**: `--all` runs every deterministic scenario in
  `tools/diagnostics/scenarios/` sorted by path and skips scenarios marked `"live": true`.
  `smoke`/`--smoke` runs `app-sweep.json` and implies `--fast` plus assertion-only scenarios
  (add `--screenshots` for full evidence); it therefore requires a running VM and installed
  app. Explicit `--scenario streaming-menu` (or `--all --include-live`) opts into live
  scenarios. Every scenario is validated on the host before touching the VM. A failed
  scenario keeps its artifacts, sends `resume` so later scenarios can still run, and makes the
  harness exit nonzero.
- **Artifacts**: `.local/e2e/<run>/` contains `run.json` (container, IPK, timings, per-scenario
  exit codes), `final-state.json`, `final-logs.json` and (full mode only)
  `final-screenshot.png`, `relay.out` (relay/guest-shell stderr), `scenarios/<name>.log` plus
  `scenarios/<name>/` with the scenario's `lease.json`, `error.json`, `failure-state.json` and
  `failure-logs.json` on failure, checkpoints (`state.json`/`logs.json`; screenshots in full
  mode) and any full-mode screenshots.
- **Prerequisite and diagnostics**: the guest needs a Python interpreter for the relay. The
  relay script is Python 2.7 and Python 3 compatible; the guest wrapper selects `python3`,
  then `python2.7`, `python2` or `python`. WebOS 4.10.2 guests provide Python 2.7 and no
  python3. `run` checks for an interpreter inside `tv1` before launching; `status` prints
  `guest_python=python3|python2.7|python2|python|none`; relay/guest-shell stderr is kept in
  `relay.out`.
- **Relay**: `tools/e2e_beanjar.py relay` exposes the guest diagnostics socket
  `/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud.preview/conf/diagnostics.sock`
  on a host Unix socket inside a unique per-run `mktemp -d` directory under `TMPDIR` (mode
  0700, socket mode 0600; the `.local/e2e` path can exceed the Unix socket path limit). The
  socket is logged in `relay.out` and the directory is removed on exit. One persistent
  `podman exec -i <container> beanjar shell tv1 -- sh -c ...` process forwards
  newline-delimited JSON frames; polling costs one socket round trip instead of spawning a
  guest shell per request. The relay forwards only diagnostics protocol frames to that guest
  socket, adds no commands, writes no guest temp scripts, uses no TCP/LAN listener and removes
  its socket and guest shell process group on exit.
- **Cleanup and state**: by default the harness kills the relay, removes the host socket and
  guest shell, releases leases through the scenario runner, and removes `conf/debug` only if
  this run created it (`--keep-debug` leaves it). A pre-existing `conf/debug` is left
  untouched unless `disable-debug` is called explicitly. The VM/container stays running unless
  `--stop-vm` is passed or `down` is invoked; `XC_TV_STATE` is never wiped. The preview app
  must be signed in for Home scenarios; the app itself may refresh `conf/tokens.json` or
  rewrite `conf/settings.json` during launch, while the harness never deletes them.

Measured warm and cold stages on the TCG Beanjar webOS 4.10.2 workbench (guest Python 2.7,
preview IPK `0.3.2-e2e-final-preview`, wall-clock and load-dependent):

| Stage | Command (from `native-app/`) | Measured |
|---|---|---|
| Cold boot | `tools/containers.sh tv up` | ~78 s |
| Preview install | `tools/e2e-beanjar.sh install --ipk <preview.ipk>` | ~13 s |
| First fast run (enable debug, launch app, `app-sweep`) | `tools/e2e-beanjar.sh --fast --scenario app-sweep` | ~54 s |
| Warm assertion-only `app-sweep` | `tools/e2e-beanjar.sh --fast --scenario app-sweep` | ~8 s (8.05 s) |
| Warm assertion-only smoke | `tools/e2e-beanjar.sh smoke` | ~8 s |
| Warm assertion-only all deterministic scenarios | `tools/e2e-beanjar.sh --fast --all` | ~14 s |
| Teardown | `tools/containers.sh tv down` | ~38 s |

For comparison, the same warm runs with full screenshot evidence (`--screenshots`) measured
~79 s (78.86 s) for `app-sweep` and ~181 s (181.32 s) for `--all`; screenshot capture,
base64 transfer and BMP-to-PNG conversion dominate that time and are skipped by the
assertion-only default. TCG VM boot and cold app launch dominate cold runs; the warm
assertion-only feedback loop is ~8 s for `app-sweep` and ~14 s for all six deterministic
scenarios while keeping idle waits, state/log assertions and state/log checkpoint artifacts.

Live cloud/BO6 matchmaking and game UI are external and cannot be a deterministic gate. The
bundled `streaming-menu.json` scenario is marked live and opt-in; it is fixed-step,
timeout-bounded and asserts only app-side state/logs after a session already exists. Add
deterministic UI/shell coverage to scenarios under `tools/diagnostics/scenarios/` instead of a
matchmaking pass/fail gate.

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
waits, scenario assertions/validation, assertion-only checkpoints/failure evidence,
paced/retried actions, log baseline defaults, lease safety, preview IPK metadata and tar
member verification, stopped-VM `tv up` recovery, refusal to write outside `.local/`,
scenario checkpoints, and the E2E relay with a mock diagnostics socket and stub podman
(no VM needed):

```sh
cd native-app && ./tests/run-host-tests.sh
```

Live Beanjar VM verification of `tools/e2e-beanjar.sh` depends on the container/VM being
available and free; host tests do not start, stop or touch VM state.
