# Local diagnostics and screenshot policy

The diagnostics bridge is an opt-in, local-only development adapter. Release builds never
start it unless debug is enabled with `conf/debug` or `XS_DEBUG=1`. Without that opt-in no
socket, listener, thread, or ring buffer is created.

## Boundary and hard limits

- `packages/core/src/ports/diagnostics_port.hpp` exposes sanitized state/log events only.
- `packages/storage/src/diagnostics_local.cpp` listens on a mode-0600 Unix socket at
  `$HOME/conf/diagnostics.sock` (never TCP/LAN). On Android debug builds,
  `platforms/android/adapters/android_debug_bridge.cpp` bridges `127.0.0.1:19847` to it.
- `packages/storage/src/input/virtual_input.cpp` feeds debug `act` commands through the
  normal app input path; `packages/core/src/application/diagnostics_redaction.*` and
  `ui_automation.*` enforce redaction and the semantic action allow list.
- No shell, file write, HTTP, token read, or account query command exists. Tokens, device
  codes, emails, gamertags, private IPs, MAC/Bluetooth addresses, serials, session IDs, and
  URL query strings are redacted before leaving the process.
- Resource caps: 512-record log ring (2048 B max message), 8 clients, 8192 B max request
  frame (`frame_too_large` closes client), 16 queued requests, 1 exclusive lease (TTL
  1-300 s), and 120 ms minimum action interval.

## Enable and connect (real TV)

Create `conf/debug` inside the installed app's existing `conf/` directory (never `mkdir conf`
on a TV) and restart the app, or launch with `XS_DEBUG=1`. Forward the TV socket over SSH:

```sh
mkdir -p .local
REMOTE_SOCK=/media/developer/apps/usr/palm/applications/io.github.batjeciftci.openxcloud/conf/diagnostics.sock
# Preview install uses io.github.batjeciftci.openxcloud.preview instead.
ssh -N -L "$PWD/.local/tv-diag.sock:$REMOTE_SOCK" tv
```

## Host CLI (`e2e/diagnostics/xc-diag`)

Defaults to `.local/tv-diag.sock` (override via `--socket` or `XC_DIAG_SOCKET`) and refuses
to write artifacts outside git-ignored `.local/`:

```sh
e2e/diagnostics/xc-diag ping
e2e/diagnostics/xc-diag state --out .local/diag/state.json
e2e/diagnostics/xc-diag logs --since 0 --limit 100 --level error --tag auth
e2e/diagnostics/xc-diag marker checkpoint-1 --detail "home loaded"
e2e/diagnostics/xc-diag screenshot --mode ui --name home
e2e/diagnostics/xc-diag screenshot --mode full --name settings-tv-composite
e2e/diagnostics/xc-diag lock --owner dev --ttl 30
e2e/diagnostics/xc-diag act down --lease TOKEN
e2e/diagnostics/xc-diag unlock --lease TOKEN
e2e/diagnostics/xc-diag panic
e2e/diagnostics/xc-diag resume
```

`screenshot` converts the app's 32-bit RGBA BMP UI readback to PNG (preserving alpha) or
writes PNG bytes from webOS `executeOneShot` for `--mode full`.

## Wire protocol

Newline-delimited JSON over the Unix socket (`{"id":N,"ok":true,...}` or
`{"id":N,"ok":false,"error":"...","message":"..."}`):

| Command | Fields | Result |
|---|---|---|
| `ping` | none | `pong`, `protocol` |
| `state` | none | sanitized `state` (`screen`, `modal`, `focus`, `actions`, `settings`, `stream`, `update`) |
| `logs` | `since`, `limit` (1..200), `level`, `tag`, `grep` | `logs`, `next`, `latest` |
| `marker` | `name` (<= 128), optional `detail` (<= 1024) | `seq` |
| `screenshot` | `mode`: `ui` or `full` | `image`: mode, mime, dimensions, size, base64, note |
| `act` | `action` (`up`/`down`/`left`/`right`/`confirm`/`back`/`menu`/`exit`/`page_up`/`page_down`/`tab`/`filter`/`pointer_move`/`pointer_click`), optional `value`/`x`/`y`/`lease` | queued semantic action |
| `lock` / `unlock` | `owner`, `ttl_ms` / `lease` | lease token / release |
| `panic` / `resume` | none | clear input/lease, stop session, latch / clear latch |

## Screenshots and preview policy

- **Authoritative/reference captures** use live TV real catalog/library/console/game data
  with PII removed or masked. **Host fixture renders** (`make preview`,
  `e2e/preview/render-ui-preview.sh`, `platforms/host/ui_preview.cpp`,
  `e2e/preview/fixtures/`) are development smoke/layout checks only, never final references.
- Raw captures stay in git-ignored `.local/`; commit only audited, compressed images under
  `docs/screenshots/`. Record TV model, OS version, build/app ID, capture mode, and date.
- **UI mode** captures the SDL renderer before `SDL_RenderPresent` (32-bit RGBA with alpha)
  and excludes the hardware video plane; never present UI readback as gameplay proof.
- **Full mode** calls webOS `executeOneShot` (`SCREEN_WITH_SOURCE_VIDEO`); refused on
  sign-in, Home, Library, Consoles, pairing, and visible raw log overlays.
- **UI capture refusals**: sign-in, pairing, and visible raw log overlays are refused in
  every build. Release UI readback masks the account chip/header.
- **Preview builds** (`XC_PREVIEW_BUILD=1`) substitute placeholder profile/console names
  (`Alex Example`, `Player#1234`, `Living Room`) while keeping the real avatar URL;
  publication still requires masking personal avatar photos.
- Mask or remove: gamertags, real names, emails, Microsoft account IDs, tokens, auth codes,
  session IDs, serials, private IPs, MAC/Bluetooth addresses, personal console names, and
  personal avatar photos. Third-party game art/footage is nominative UI demonstration only
  with attribution and disclaimer; never fabricate or edit game frames.
