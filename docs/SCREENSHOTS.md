# Screenshots

Ten real-data app UI captures on LG OLED65G45LW (webOS 11.2.0), OpenXCloud 0.2.1 preview
build (`io.github.batjeciftci.openxcloud.preview`), English UI, plus a six-image GTA VI
Remote Play gallery captured on the Beanjar LG webOS 4.10.2 TV VM. Click any image for the
full-size 1920x1080 WebP.

| | |
|:---:|:---:|
| [![Home](screenshots/home.webp)](screenshots/home.webp) | [![Library](screenshots/library.webp)](screenshots/library.webp) |
| Home | Library |
| [![Library search](screenshots/library-search.webp)](screenshots/library-search.webp) | [![Library filters](screenshots/library-filters.webp)](screenshots/library-filters.webp) |
| Search | Filters |
| [![Library scrolled](screenshots/library-scrolled.webp)](screenshots/library-scrolled.webp) | [![Consoles](screenshots/consoles.webp)](screenshots/consoles.webp) |
| Library scroll | Consoles |
| [![Guide](screenshots/guide.webp)](screenshots/guide.webp) | [![Profile](screenshots/profile.webp)](screenshots/profile.webp) |
| Guide | Profile |
| [![Settings audio/video](screenshots/settings-video.webp)](screenshots/settings-video.webp) | [![Settings streaming](screenshots/settings-streaming.webp)](screenshots/settings-streaming.webp) |
| Settings: audio and video | Settings: streaming |

## App UI capture provenance

This provenance applies to the ten app UI images above.

- Device: LG OLED65G45LW, webOS 11.2.0. Build: 0.2.1 preview, English.
- Data: live TV catalog/library, preview identity placeholders (`Alex Example`,
  `Player#1234`, `Living Room`) and a non-personal avatar. All captures were audited for PII;
  tokens, real account data, private IPs, device addresses and session IDs are absent.
- Capture: SDL UI readback at 1920x1080. NDL video is not included in these ten app UI
  images; see the GTA VI Remote Play gallery below for full composite captures.
- Format: lossy 1920x1080 WebP. Raw captures, logs and metadata stay local and git-ignored.

## GTA VI Remote Play gallery

| | |
|:---:|:---:|
| [![OpenXCloud Home with Grand Theft Auto VI artwork, Jump back in cards and Living Room console](screenshots/gta6-home.webp)](screenshots/gta6-home.webp) | [![OpenXCloud Consoles screen with linked Living Room Xbox Series S console](screenshots/gta6-consoles.webp)](screenshots/gta6-consoles.webp) |
| **Home** ([gta6-home.webp](screenshots/gta6-home.webp)): Grand Theft Auto VI artwork, Jump back in cards and linked Living Room console. | **Consoles** ([gta6-consoles.webp](screenshots/gta6-consoles.webp)): Living Room Xbox Series S console with its Remote play action. |
| [![OpenXCloud Home with Grand Theft Auto VI playing live in the floating PiP window](screenshots/gta6-pip-home.webp)](screenshots/gta6-pip-home.webp) | [![Live GTA VI Remote Play gameplay at the twilight gas station](screenshots/gta6-remote-play-01.webp)](screenshots/gta6-remote-play-01.webp) |
| **PiP** ([gta6-pip-home.webp](screenshots/gta6-pip-home.webp)): Home browsing while Grand Theft Auto VI plays live in the floating PiP window. | **Remote Play** ([gta6-remote-play-01.webp](screenshots/gta6-remote-play-01.webp)): twilight gas-station opening. |
| [![Live GTA VI Remote Play cinematic close-up at the gas station](screenshots/gta6-remote-play-02.webp)](screenshots/gta6-remote-play-02.webp) | [![Live GTA VI Remote Play gameplay walking past the gas pumps](screenshots/gta6-remote-play-03.webp)](screenshots/gta6-remote-play-03.webp) |
| **Remote Play** ([gta6-remote-play-02.webp](screenshots/gta6-remote-play-02.webp)): cinematic close-up at the gas station. | **Remote Play** ([gta6-remote-play-03.webp](screenshots/gta6-remote-play-03.webp)): walking past the pumps. |

### GTA VI Remote Play capture provenance

- Device: Beanjar LG webOS 4.10.2 TV VM (55SM9000PUA, Beanjar 0.9.0), captured 2026-12-20.
- Build and locale: local clean release-branded OpenXCloud 0.4.3 capture build
  (`io.github.batjeciftci.openxcloud`, no preview watermark or ribbon) with preview
  placeholder identity (`Alex Example`, `Player#1234`, `Living Room`) and a non-personal
  cartoon burger avatar; English UI.
- Data: live catalog, library and linked Xbox Series S console plus a live Grand Theft Auto VI
  Remote Play session over xHome.
- Capture: full TV/NDL composite at 1920x1080 including the live software-decoded H.264 game
  video and OpenXCloud SDL overlays. This is a VM capture, not physical-TV verification.
- PII audit: all six captures and their capture metadata were reviewed before publication. No
  tokens, emails, real gamertags, real names, account IDs, private IPs, MAC/Bluetooth
  addresses, serials or session IDs are visible; in-game dialogue is fictional game content.
- Format: lossy 1920x1080 WebP (quality 90, sharp YUV, metadata stripped), about 0.75 MiB in
  total. Raw PNGs, logs and metadata stay local and git-ignored.

## Usage and trademarks

These images are for UI demonstration and reference only. Grand Theft Auto VI, its artwork,
characters and gameplay footage, and all other game titles, cover art and marks belong to
their owners and are not OpenXCloud branding. Do not use game artwork or footage as project
branding, store art or paid marketing without permission. See
[DIAGNOSTICS.md](DIAGNOSTICS.md) and [brand/README.md](../brand/README.md) for capture and
privacy rules.

OpenXCloud is an independent, non-commercial hobby project, not affiliated with or endorsed
by Microsoft/Xbox, LG/webOS, Samsung/Tizen or game publishers.
