# OpenXCloud console UI previews

Deterministic host renders of the OpenXCloud console UI: neutral ink surfaces, quiet chrome,
white focus rings, and a single green accent. Preview assets use sample artwork, a sample
avatar, and stand-in fonts; TV fonts and artwork differ. In PiP shots the dark rectangle in the
dock is where the live NDL video plane appears on TV.

![Overview](docs/ui-preview/overview.jpg)

- **1080p set (39 images):** [`docs/ui-preview/1080p/`](docs/ui-preview/1080p/)
- **720p legacy set (39 images):** [`docs/ui-preview/720p/`](docs/ui-preview/720p/)
- **Preview IPK:** local-only build artifact at `native-app/dist/io.github.batjeciftci.openxcloud_0.1.11-preview_arm.ipk` (gitignored; not present in a clean checkout), built with `native-app/tools/build-webos.sh --preview 0.1.11`. The IPK filename keeps the `-preview` marker while `appinfo.json` and package metadata stay numeric `0.1.11` for webOS registration; staged `icon.png` and `icon_large.png` carry the diagonal PREVIEW badge from `native-app/tools/preview/`. Release icons in `native-app/webos/app/` stay unchanged.

## What is covered

| Area | Shots |
|---|---|
| Home / Cloud library | `home`, `home-tabs-focus`, `home-search-focus`, `home-hover`, `home-exit-confirm`, `home-console-focus`, `home-pad`, `home-ps`, `home-noconsoles`, `home-pip`, `home-pip-paused`, `home-exit-session-confirm` |
| Consoles | `consoles` |
| Settings | `settings`, `settings-action`, `settings-codec-region`, `settings-confirm`, `settings-pip` |
| Search | `search`, `search-result`, `search-empty`, `search-pip` |
| Controllers / pairing | `pairing`, `pairing-confirm`, `pairing-tvsettings`, `pairing-pip` |
| Sign-in / connect / error | `signin`, `signin-wait`, `connecting`, `connecting-logs`, `error`, `error-logs` |
| In-session overlays | `stream-menu`, `stream-menu-confirm`, `stream-menu-quit-confirm`, `stream-hint`, `hud`, `log-overlay`, `idle` |

Home has Cloud / Consoles / Settings tabs, an integrated Cloud search field, spotlight hero,
a 5x2 rail with lazy artwork, and a floating bottom-right PiP dock. Search opens the on-screen
keyboard directly and remembers the session query and results. Settings opens from row 0 every
time, includes quality (Auto/720p/1080p/1080p HQ), frame rate, link-aware Auto/manual bitrate,
codec, cloud region, IPv6 preference, audio buffer, language (System plus all ten supported
locales), HUD/logs, and controller options. The Performance HUD fixture shows the current network
metrics: fps, bitrate, cap and reason, data-channel ping, delivery gap (max/p95), jitter, loss,
RX buffer, decoded frames/lag, keyframe age, queues and audio stats. Dialogs guard quit, end
session, sign out, and restore defaults; hover is a quiet secondary state that clears on
navigation input and hides the cursor after 3 seconds.

## Deterministic previews versus live device captures

These renderer fixtures are the primary source for reproducible marketing/preview screenshots:
seeded sample data, host SDL2 software renderer, fixed outputs. The opt-in local diagnostics
bridge (`docs/DIAGNOSTICS.md`) is for hardware verification and real-device bug repros (NDL video
plane, codec/PiP/overlay states) and for worker checkpoints. Its SDL UI readback does not include the
NDL video plane, the PiP hole is intentionally transparent, and full TV composite capture depends on
the TV's webOS screenshot service. Never use a real account's data or publish unredacted device
captures; prefer the seeded fixtures for marketing.

## Regenerate

Requires a host C++17 compiler and SDL2 development files (`pkg-config sdl2`). From the
repository root:

```sh
native-app/tools/render-ui-preview.sh /tmp/xcloud-ui-preview \
  /path/to/avatar.png native-app/webos/app/logo.png /path/to/art-dir
# outputs 1080p and 720p BMPs plus logs; every live PiP shot prints
# [pip-hole] <name> center_alpha=0 (expected 0)
```

The renderer writes 32-bit BMPs with alpha preserved so PiP transparency can be verified. The
checked-in `docs/ui-preview/*/*.png` files are RGB PNGs flattened over black (`magick input.bmp
-background black -alpha remove -alpha off -type TrueColor output.png` or equivalent), so the alpha
0 PiP hole appears as black in the PNGs. The overview JPEG is a 1980x1276 labeled 4x4 contact
sheet composed from the 1080p PNGs. Set `XS_PREVIEW_FONTS` to override the font directory (for
example a directory containing LG-style display fonts). The renderer source is
`native-app/app/preview/ui_preview.cpp` and is not linked into shipping binaries.
