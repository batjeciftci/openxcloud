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
# Release install:
REMOTE_SOCK=/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud/conf/diagnostics.sock
# Preview install side by side (own app directory/conf, separate sign-in and debug marker):
# REMOTE_SOCK=/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud.preview/conf/diagnostics.sock
ssh -N -L "$PWD/.local/tv-diag.sock:$REMOTE_SOCK" tv
```

Use the path printed by the debug log for `REMOTE_SOCK` (it depends on the app install location and
webOS version). Preview builds install under app id
`io.github.batjeciftci.openxcloud.preview` with their own `$HOME/conf` (isolated tokens/settings;
do not auto-copy release tokens). Keep this tunnel open in a separate terminal while running the
CLI. The CLI defaults to `.local/tv-diag.sock`; override it with `--socket PATH` or
`XC_DIAG_SOCKET`. No TCP port is opened on the TV.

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
tools/xc-diag screenshot --mode ui --name home # .local/diagnostics/home.png (release masks account chip; audit/mask before sharing, see screenshot policy)
tools/xc-diag screenshot --mode full --name settings-tv-composite
tools/xc-diag screenshot --out .local/diag/foo.png
```

`xc-diag screenshot` converts the app's 32-bit BMP UI readback to PNG (preserving alpha) by default;
a `.bmp` output path writes the raw readback. `--mode full` returns the webOS PNG bytes unchanged
when the platform capture service is available.

### Semantic UI contract

`state` / `ui state` returns the current sanitized state:

- `screen`: `signin`, `busy`, `home`, `library`, `consoles`, `settings`, `pair`,
  `streaming`, `error`.
- `modal`: `none`, `home_quit`, `guide`, `profile`, `profile_sign_out`, `settings_sign_out`,
  `settings_restore_defaults`, `update_checking`, `update_up_to_date`, `update_available`,
  `update_error`, `update_browser_error`, `pair_unpair`, `stream_end_session`, `stream_quit_app`,
  `stream_restart_console`.
- `idle`, `busy`, `loading`, `busy_title`, `busy_detail`, `has_error`, error fields.
- `focus`: `{path, kind, id, label}` for the focused header entry, Jump back in card, Home lower
  console/featured tile, Library search field/keyboard/filter/card, Console card, Guide/Profile
  row, Settings category or row, Pair row, stream menu or dialog button. Current paths:
  - header: `<screen>/header/<id>` (for example `home/header/nav:home`; IDs `nav:guide`,
    `nav:home`, `nav:consoles`, `nav:library`, `nav:controllers`, `nav:profile`); empty Home and
    Consoles screens keep the header focused so D-pad input is never a dead end;
  - Home: `home/jump/title:<gameId>`, `home/lower/console:<n>`, `home/lower/featured:<gameId>`;
  - Library: `library/search/search:field`, `library/search/keyboard/key:<KEY>`,
    `library/filters/filter:<slug>`, `library/grid/title:<gameId>`;
  - Consoles: `consoles/grid/console:<n>`;
  - Guide/Profile overlays: `<screen>/guide/guide:<id>`, `<screen>/profile/profile:<id>`;
  - Settings: `settings/categories/category:<slug>`, `settings/rows/setting:<slug>`;
  - Pair: `pair/pair:scan`, `pair/pair:paired:<n>`, `pair/pair:device:<n>`;
  - Streaming menu: `streaming/menu/menu:<id>`; dialogs: `<screen>/dialog/dialog:confirm|cancel`.
- `actions`: visible semantic actions for the current screen and visible Library scroll viewport, with stable IDs and labels
  (`nav:*` including `nav:consoles`, `search:field`, `search:clear`, `title:<gameId>`,
  `console:<n>`, `featured:<gameId>`, `filter:<slug>` for six multi-select facets, `guide:*`,
  `profile:*` including `profile:close`, `category:<slug>`, `setting:<slug>` including
  `setting:check_for_updates` and `setting:automatic_update_check`, `key:<KEY>`, `pair:*`,
  `menu:*`, `dialog:*`, `action:*`), plus selected/focused booleans. Only cards in the
  visible Library scroll viewport are listed (absolute title IDs follow the scroll offset),
  Settings lists the active category's rows, and an open Guide/Profile/confirm/update dialog
  replaces the background page's actions. Update status dialogs expose `dialog:confirm` (primary:
  `Close`, `Open release page` or `Try again`) and, for available/error dialogs, `dialog:cancel`
  (`Close`). The selected dialog action is reported in `focus` (`kind: "dialog"`, `id`
  `dialog:confirm` or `dialog:cancel`, path `<screen>/dialog/<id>`) and mirrored by each action's
  `focused` boolean; there is no separate update focus field. `update.dialog` identifies the
  visible status dialog and `update.checking` reports whether a check is in flight. While the
  inline Library keyboard is open it lists all keyboard keys and reports the focused key.
- `settings`: all setting indices and visible values (resolution, fps, bitrate, codec, audio buffer,
  locale, cloud region, IPv6, HUD, logs, controller layout/deadzone, automatic update check).
- `update`: `current_version`, `auto_check`, `checking`, `dialog` (`none`, `checking`,
  `up_to_date`, `available`, `network_error`, `server_error`, `browser_error`),
  `latest_version`, `release_url` (only the fixed release page URL built from a validated
  version), `toast_count`, `toast_visible` and `toast_text`. Update state is sanitized and
  contains no account or device identifiers; the toast overlay is informational and hidden
  (with paused expiry) whenever a modal, overlay, dialog or full-screen screen is active, so
  automation drives updates through the Settings rows and dialog actions.
- `stream`: active/streaming/menu/PiP live/paused/background/cloud/item/region/dimensions/codec/
  cap, and `stats` (video frames/bytes/keyframes/audio packets, decoded/errors, dropped audio,
  RTP packets/lost/recovered/nacks/PLIs). `background` reflects the session background flag that
  gates paused media/RTCP/REMB/adaptive work while Stream's keepalive continues; `pip_live` is live
  NDL PiP and `pip_paused` is the paused fallback after an NDL resize failure.
- `input`: capabilities list, physical gamepad presence/name, pointer state, virtual input pending
  count.
- `signin`: waiting/code_ready/seconds_left/error only. The device code, verification URI and QR
  contents are never included.
- `search`: inline Library `query`, matching `results` count, first visible grid `scroll_row`
  and `visible_rows`; present on all screens as the retained Library search state.
- `pair`, `device` summaries.

`act` / `ui act` accepts only this allow-list:

| Action | Extra fields | Behavior |
|---|---|---|
| `up`, `down`, `left`, `right`, `confirm`, `back`, `menu`, `exit`, `page_up`, `page_down` | none | Remote semantic action; in UI screens goes through `on_key`; while streaming with the menu closed goes through the production virtual gamepad path (a minimum-hold tap); `menu` toggles Guide on shell screens and `menu`/`exit` opens the stream menu while streaming. |
| `tab` | `value`: `cloud`, `consoles`, `settings`, `library` | Legacy semantic navigation through the production pointer path: `cloud` opens Home, `consoles` opens the Consoles screen, `settings` opens the floating Settings overlay and `library` opens the Library screen. These are destinations, not visible tab widgets. |
| `filter` | `value`: `recent`, `all`, `game_pass`, `cloud` (`cloud_gaming`/`cloud_playable` aliases), `free_to_play`, `owned` | Toggles that Library facet with AND semantics (All clears all facets); opens Library focused on the filter chip row when needed. |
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
tools/xc-diag wait-state screen=consoles modal=none --timeout 10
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
    {"wait_state": {"focus.id": "setting:video_quality"}},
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
`native-app/tools/diagnostics/scenarios/` (`home-settings.json`, `settings-update.json`,
`consoles-browse.json`, `guide-profile.json`, `library-search-filters.json`,
`streaming-menu.json`). The `settings-update` scenario opens Settings, pages to Account and
verifies the Check for updates / Automatic update check rows without triggering a network check.
The `consoles-browse` scenario expects the Consoles screen (`screen: consoles`) before returning
Home; `guide-profile` opens the Guide via `menu`, opens Profile through the header avatar pointer
target, then clicks the Sign out row and expects the `profile_sign_out` confirmation (not a
dismissed overlay), cancels it with Back, and dismisses Profile by clicking outside the panel.
`library-search-filters` opens Library through `tab: library`, toggles Game Pass + Cloud gaming
(focusing the second chip), clears with All, opens the inline keyboard through the search field
pointer target, and closes it with Back before returning Home. The repository's `.local/`
directory is git-ignored; keep raw captures and artifacts there and copy only selected, audited
images into tracked docs as described in the screenshot policy below.

## Screenshots and preview policy

### Authoritative captures versus development renders

- **Authoritative verification, reference and README/marketing captures** come from the
  live TV with **real catalog, library, console, Remote Play and game data**. PII must be
  removed or masked before publication; no synthetic or fixture-data capture is a final
  reference.
- **Deterministic host fixture renders** (`native-app/tools/render-ui-preview.sh`,
  `native-app/app/preview/ui_preview.cpp` and the tracked fixtures in
  `native-app/tools/preview/fixtures/`) are for fast development smoke and layout checks
  only. They use placeholder identity and fixture art/avatar, perform no network requests and
  must not be published as authoritative references. Update-related preview states cover the
  Settings update rows, status dialogs, localized long strings, toasts on Home/Library/Settings,
  stacked toasts and PiP-safe placement (`settings-update-*`, `home-toast*`, `library-toast`,
  `settings-toast`, `settings-pip-toast`, `home-pip-toast`). Preview build binaries also disable
  the opt-in automatic update check network call entirely.
- Raw captures and inspection artifacts stay under the git-ignored `.local/` directory.
  Only selected, audited, compressed images may be copied into tracked docs/assets. Record
  the source with each published image (TV model, webOS version, build/app id, capture mode
  and date) and keep a PII audit with the task/report.
- Review every candidate image and its metadata/logs for PII, notifications, account data
  and third-party marks before publication. If anything personal or uncertain remains, do
  not publish it.

### Capture paths

1. **UI-only readback (`--mode ui`)** reads the SDL renderer right before `SDL_RenderPresent`
   as 32-bit RGBA/BMP and preserves alpha. The NDL hardware video plane is not part of the
   SDL renderer, so on webOS the live game video will not appear in this capture. In PiP
   mode the transparent rounded video hole is intentional and stays alpha 0 in the
   BMP/PNG; flattening it for a published image shows a dark rectangle where the hardware
   plane sits. Use UI readback for shell/settings/reference UI evidence, not as proof of
   game video.
2. **Full TV/NDL composite (`--mode full`)** asks the webOS screenshot service for
   `executeOneShot` with method `SCREEN_WITH_SOURCE_VIDEO` (trying
   `luna://com.webos.service.tv.capture/executeOneShot`, then
   `luna://com.webos.service.capture/executeOneShot`). Availability depends on TV
   model/firmware and HDCP/content protection; test it on the actual TV before relying on
   it for game video. When it succeeds, the service writes a PNG (UI plus source video
   plane where supported) which the bridge reads and returns over the local socket. If the
   service is unavailable, returns an error, or cannot include the NDL source plane, report
   that limitation exactly and use source-only UI evidence where appropriate; never fake,
   composite or edit game frames. Source-only captures must be labelled as such and must
   not be presented as full composite proof.

### Privacy, PII and identity rules

Mask or replace all PII in any image or artifact that leaves `.local/`:

- gamertag, display name, real name, email and Microsoft account IDs;
- tokens, authorization codes, device codes, session IDs and console serials;
- private IPv4/IPv6 addresses, MAC addresses and Bluetooth device addresses;
- personal console names;
- personal avatar photos.

Use the preview placeholder identity text (`Player#1234`, `Alex Example`, empty real
name; console names `Living Room`, `Bedroom`, `Studio`) and a neutral avatar when masking
identity. Real catalog art and game titles are allowed in audited captures after review.
Real avatar retention is allowed only when the photo is non-personal or explicitly
approved; otherwise replace it with a neutral avatar.

- Release-build UI readback masks the top-right account-chip/header area on Home, Library,
  Consoles and Settings before encoding, plus the open Guide sidebar or Profile panel on
  Home, Library and Consoles, and records `account chip masked` in `note`.
- Preview builds (`tools/build-webos.sh --preview`) compile in `preview_identity.hpp`:
  profile text becomes `Player#1234` / `Alex Example` with an empty real name and console
  names become `Living Room`, `Bedroom`, `Studio`, while the real avatar photo URL is still
  retained (the photo is not cleared or skipped) and real tokens/catalog requests use the
  signed-in account. Preview UI readback leaves those placeholder account surfaces (and open
  Guide/Profile overlays) unmasked on Home, Library, Consoles and Settings so preview captures
  look complete and records `preview placeholder text identity unmasked (avatar retained)` in
  `note`. This is preview
  capture behavior, not a publication exemption: a personal avatar photo must still be
  replaced or masked (or documented as non-personal/approved) before publishing.
- Preview builds install side by side under app id
  `io.github.batjeciftci.openxcloud.preview` with their own `$HOME/conf` and tokens. Sign
  in separately in the preview app or deliberately seed local credentials into the preview
  `conf/`, never print secrets, and leave release data untouched. Preview IPKs are
  local-only and never published to Homebrew; release builds keep account-chip masking and
  all screenshot refusals unchanged.
- UI screenshots are refused on the sign-in screen (device code/QR are credentials), on
  the controller pairing screen (device addresses), and whenever a raw on-screen log panel
  is visible (the Busy/Error log overlay or Streaming with session logs enabled; use the
  sanitized `logs` command or disable the log overlay). This is enforced by the app in all
  builds, including preview.
- Full composite capture is raw TV pixels and is refused on the sign-in screen, on Home,
  Library and Consoles (account avatar/header), on controller pairing and whenever a raw log
  panel is visible (show log overlay or Streaming with session logs enabled), also in preview
  builds. Settings and Streaming without the log panel are allowed; the CLI `--mode full`
  example above uses Settings so it is allowed. Always review composite captures for PII and
  crop/redact account identifiers before keeping or sharing them.
- The CLI refuses to write outside `.local/`; raw captures remain local until a selected,
  audited image is copied into tracked docs with source metadata.

### Third-party and game imagery

Game titles, game art, console UI screenshots and gameplay captures are shown for
nominative reference and UI demonstration only. OpenXCloud is an independent hobby project
and is not affiliated with, endorsed by or sponsored by Microsoft/Xbox, game publishers,
LG/webOS or Samsung/Tizen. Do not use game logos or third-party artwork as project branding.
Avoid store or paid-marketing use of third-party game imagery without permission. Include
attribution and the project disclaimer (see
[README](../README.md#disclaimer-and-licence)) when publishing game screenshots or art.

A GTA 6 Remote Play capture is allowed only if the linked Xbox has the game installed and
licensed and a real full-TV composite capture succeeds. If either condition is not met,
report the limitation; never fabricate, substitute or edit game frames to imply a capture.

## Worker/QA real-device workflow

1. Use the local dev TV signed in for the real catalog, library, console and Remote Play data
   being verified. Preview builds install side by side under app id
   `io.github.batjeciftci.openxcloud.preview` with an isolated `$HOME/conf`; sign in separately
   on the preview app or deliberately seed local test credentials into the preview `conf/`,
   never print secrets, leave release app data untouched, and add the preview app's own
   `conf/debug` marker. Mask PII per the screenshot policy before any artifact leaves `.local/`.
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
