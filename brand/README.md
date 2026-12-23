# OpenXCloud brand assets

Platform-neutral assets shared by all targets. Platform trees adapt sizes and packaging only.

## Files

- `openxcloud-mark.svg`, `openxcloud-mark-lime.svg`: Ink and Signal Lime marks.
- `openxcloud-app-icon.svg`, `openxcloud-app-icon-512.png`: Ink tile with Lime mark.
- `openxcloud-splash.svg`: 1920x1080 splash source with the `CLOUD GAMING, NATIVELY` tagline.
- `../native-app/webos/app/`: release webOS icon, large icon, logo and splash.
- `../native-app/tools/preview/`: generated ribbon versions of both icons, monochrome white
  UI logo and splash. Regenerate with `native-app/tools/render-preview-icon.py` (Python 3,
  Pillow, Liberation Sans Bold).

Palette: Ink `#0B1115`, Signal Lime `#7CF25A`, Paper `#F4F7FB`, Slate `#9BA6AD`. Preview
ribbon: `#1668F0`.

## Rules

- Product name: **OpenXCloud**; webOS app id: `io.github.batjeciftci.openxcloud`.
- Do not use Xbox/Microsoft, LG/webOS or Samsung/Tizen names or logos in the app name, icon,
  logo, splash or window title. Compatibility references are nominative only.
- Preview builds carry the diagonal PREVIEW ribbon on every brand surface: icons, in-app
  logo, splash and preview Homebrew manifest icon. Release assets stay unbadged.
- OpenXCloud is an independent, non-commercial hobby and community project, not affiliated
  with or endorsed by Microsoft/Xbox, LG/webOS or Samsung/Tizen.
