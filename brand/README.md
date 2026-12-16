# OpenXCloud brand

Platform-neutral master brand assets for OpenXCloud (webOS first; Tizen, Android and other
platforms reuse the same mark, palette and wordmark). Platform-specific app metadata,
icons and splash files live in each platform tree (currently `native-app/webos/app/`).

**Identity:** OpenXCloud is an independent, non-commercial hobby/community project that
maximizes native performance on all smart TVs and devices while also keeping older/less
powerful hardware usable. It is not
affiliated with, endorsed by, sponsored by, or part of Microsoft/Xbox, LG/webOS or
Samsung/Tizen. Do not use those names or logos in the product name, mark, icon, splash,
wordmark or artwork; compatibility references in documentation are nominative only.

## Concept — "Open Stream"

An open ring (O for **Open**, the portal/screen, the cloud loop) with a play triangle
exiting through the opening. One continuous gesture: open access to streaming play.
No cloud cliché, no controller cliché; survives 16 px, one colour and reversed.

## Palette

| Token | Hex | Use |
|---|---|---|
| Ink | `#0B1115` | Primary background, app-icon tile, mark on light |
| Signal Lime | `#7CF25A` | Primary accent, mark on Ink, active/stream state |
| Paper | `#F4F7FB` | Wordmark and body text on Ink |
| Slate | `#9BA6AD` | Secondary text/taglines on Ink |

## Files

- `openxcloud-mark.svg` — Ink mark on transparent (light surfaces)
- `openxcloud-mark-lime.svg` — Signal Lime mark on transparent (dark surfaces, `logo.png`)
- `openxcloud-app-icon.svg` / `openxcloud-app-icon-512.png` — Ink rounded tile + Lime mark
- `openxcloud-splash.svg` — 1920×1080 platform-neutral splash source (wordmark:
  Liberation Sans Bold, `OPEN` + Lime `X` + `CLOUD`, tagline "CLOUD GAMING, NATIVELY")
- `PLATFORMS.md` — multi-platform application rules (webOS now; Tizen, Android and other
  targets reuse this master identity and only adapt packaging/asset sizes)
- `../native-app/tools/preview/icon.png` (80 px) and `icon_large.png` (130 px): generated
  preview-build icons with a diagonal bright blue (`#1668F0`) PREVIEW ribbon and Paper text,
  overlaid on the webOS release icons. Preview blue is a non-release overlay accent, not part
  of the product palette; release icons in `native-app/webos/app/` stay unchanged. Regenerate
  with `native-app/tools/render-preview-icon.py` (Python 3, Pillow, Liberation Sans Bold).

## Usage

- App icons (webOS): `native-app/webos/app/icon.png` (80 px), `icon_large.png` (130 px),
  `logo.png` (256 px transparent mark), `splash.png` (1920×1080), `iconColor: #0B1115`.
  Future platform trees reuse the same master mark/palette/splash source.
- Minimum mark size 16 px; keep clear space of at least ¼ of the ring width.
- Do not rotate, outline, recolour outside the palette, or place the Lime mark on a light
  background (use the Ink mark). Do not add gradients or shadows to the mark.
- Homebrew manifest `iconUri` points at `native-app/webos/app/icon_large.png` on `main`.
- This is a community project; do not combine the mark with Microsoft/Xbox or LG/webOS
  logos or imply endorsement.
