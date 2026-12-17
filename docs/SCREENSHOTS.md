# Screenshots

Ten real-data captures of OpenXCloud on an LG OLED65G45LW (webOS 11.2.0), taken on 2026-12-17
from the OpenXCloud 0.2.1 preview build (`io.github.batjeciftci.openxcloud.preview`) in English.
Every image is a full-size 1920x1080 WebP of an SDL UI readback; click any image or filename to
open the full-size file. See the [README](../README.md) for the project overview.

## Gallery

| Home | Consoles |
|:---:|:---:|
| [![OpenXCloud Home screen with real catalog art, Jump back in cards and Your consoles row](screenshots/home.webp)](screenshots/home.webp) | [![OpenXCloud Consoles tab with a linked Living Room Xbox Series S console](screenshots/consoles.webp)](screenshots/consoles.webp) |
| **Home** ([home.webp](screenshots/home.webp)): hero backdrop, five Jump back in cards and the linked console row. | **Consoles** ([consoles.webp](screenshots/consoles.webp)): linked Living Room Xbox Series S console in Standby with its Remote play Play action. |
| **Library** | **Library filters** |
| [![OpenXCloud Library showing the All games five-column grid](screenshots/library.webp)](screenshots/library.webp) | [![OpenXCloud Library with Game Pass and Cloud gaming filters active](screenshots/library-filters.webp)](screenshots/library-filters.webp) |
| **Library** ([library.webp](screenshots/library.webp)): continuous five-column card grid with inline search and multi-select facet chips. | **Library filters** ([library-filters.webp](screenshots/library-filters.webp)): Game Pass and Cloud gaming active together (AND filter), showing 2924 matching games. |
| **Library search** | **Library scrolled** |
| [![OpenXCloud Library search for HALO showing eight results](screenshots/library-search.webp)](screenshots/library-search.webp) | [![OpenXCloud Library scrolled down to the A titles](screenshots/library-scrolled.webp)](screenshots/library-scrolled.webp) |
| **Library search** ([library-search.webp](screenshots/library-search.webp)): inline search for HALO with eight live results and the query kept in the header. | **Library scrolled** ([library-scrolled.webp](screenshots/library-scrolled.webp)): scrolled into All games to the A titles with focus tracking and cover art lookahead. |
| **Settings: Audio & video** | **Settings: Streaming** |
| [![OpenXCloud Settings Audio and video panel with sliders and wrapped help text](screenshots/settings-video.webp)](screenshots/settings-video.webp) | [![OpenXCloud Settings Streaming panel with language, region and input options](screenshots/settings-streaming.webp)](screenshots/settings-streaming.webp) |
| **Settings: Audio & video** ([settings-video.webp](screenshots/settings-video.webp)): Video quality, Frame rate, Maximum bitrate, Video codec and Audio buffer controls with full wrapped help. | **Settings: Streaming** ([settings-streaming.webp](screenshots/settings-streaming.webp)): Stream language, Cloud region, Prefer IPv6 and Performance HUD controls. |
| **Guide** | **Profile** |
| [![OpenXCloud Guide sidebar with placeholder profile, Last played card and Play button](screenshots/guide.webp)](screenshots/guide.webp) | [![OpenXCloud Profile menu with preview placeholder identity and menu actions](screenshots/profile.webp)](screenshots/profile.webp) |
| **Guide** ([guide.webp](screenshots/guide.webp)): floating sidebar with placeholder profile, Last played card, Play action, quick navigation and bottom shortcuts. | **Profile** ([profile.webp](screenshots/profile.webp)): avatar menu with placeholder identity, online status, My consoles, Controllers, Settings, Search and Sign out. |

## Capture provenance

This provenance applies to all ten images above.

- **Device:** LG OLED65G45LW, webOS 11.2.0.
- **Build and locale:** OpenXCloud 0.2.1 preview (`io.github.batjeciftci.openxcloud.preview`),
  English UI (`en-US`).
- **Data:** live TV catalog, library and console data from the signed-in session, with the preview
  identity placeholders: profile `Alex Example` / `Player#1234`, console `Living Room`, and a
  non-personal cartoon burger avatar.
- **Capture mode:** SDL UI readback at 1920x1080; the NDL hardware video plane is not included.
  Captured 2026-12-17.
- **PII audit:** all ten captures and their capture metadata were reviewed before publication. No
  tokens, emails, personal gamertags, real names, private IPs, MAC/Bluetooth addresses, serials or
  session IDs are present. The preview build leaves the placeholder account text unmasked by
  design, and the retained avatar is non-personal.
- **Format:** full-size 1920x1080 lossy WebP (quality 90, sharp YUV, metadata stripped), about
  1.6 MiB in total. No raw PNGs are tracked; raw captures, logs and capture metadata stay local
  and git-ignored.
- **Game footage, GTA 6 and Remote Play composites:** not included. Full TV/NDL composite capture
  (`--mode full`) was unavailable on this TV, so this gallery contains no gameplay video or Remote
  Play composite captures. Game cover art such as Grand Theft Auto VI visible in the Home and
  Library UI is catalog artwork only; no GTA 6 gameplay capture is implied or present.

## Usage, copyright and trademarks

These captures are published for nominative reference and UI demonstration only. Game titles,
cover art and related marks belong to their respective owners and appear because they are part of
the live catalog and library UI; they are not OpenXCloud branding. Do not use game logos or
third-party artwork as project branding, and do not reuse these images for store listings or paid
marketing without permission from the rights holders. See
[DIAGNOSTICS.md](DIAGNOSTICS.md#third-party-and-game-imagery) and
[brand/README.md](../brand/README.md).

OpenXCloud is an independent, non-commercial hobby and community project. It is not affiliated
with, endorsed by or sponsored by Microsoft/Xbox, LG/webOS, Samsung/Tizen or any game publisher.
Xbox, xCloud, webOS, Tizen and all game titles and artwork are trademarks or copyrights of their
respective owners. Compatibility references are nominative only. See the
[README disclaimer](../README.md#disclaimer-and-licence).

Raw captures stay local and git-ignored; only these audited, compressed WebP images are tracked
under `docs/screenshots/`. To refresh them, follow the screenshot policy in
[DIAGNOSTICS.md](DIAGNOSTICS.md#screenshots-and-preview-policy).
