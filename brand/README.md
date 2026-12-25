# OpenXCloud brand assets

Platform-neutral assets shared by all targets. The brand mark is **Arched Cloud X**: four
crisp paths forming a cloud silhouette cut by a negative-space X (`viewBox="0 0 256 256"`).
Platform trees adapt sizes and packaging only.

## Files

- `openxcloud-mark.svg`: OLED Black (`#000000`) Arched Cloud X mark.
- `openxcloud-mark-lime.svg`: Signal Lime (`#7CF25A`) Arched Cloud X mark.
- `openxcloud-mark-white.svg`: Monochrome white (`#FFFFFF`) Arched Cloud X mark.
- `openxcloud-app-icon.svg`, `openxcloud-app-icon-512.png`: Solid OLED Black rounded tile
  (`rx="56"`) with Signal Lime mark.
- `openxcloud-splash.svg`: Minimal 1920x1080 pure `#000000` OLED splash with the Signal Lime
  Arched Cloud X mark above an ExtraBold/Black geometric vector `OPENXCLOUD` wordmark (no
  `<text>` elements, no external font dependency, no tagline).
- `../native-app/webos/app/`: release webOS icon (80x80), large icon (130x130), logo
  (256x256) and RGB splash (1920x1080).
- `../native-app/tizen/app/`: release Tizen icon (512x512, copy of
  `openxcloud-app-icon-512.png`) and logo (256x256, copy of `../native-app/webos/app/logo.png`).
- `../native-app/tools/preview/`: generated ribbon versions of both icons, monochrome white
  UI logo and splash.

## Usage

- **Minimum size**: 16 px height for standalone marks.
- **Clear space**: keep at least 1/4 of the mark height clear on all sides.
- **Palette tokens**: OLED Black `#000000`, Signal Lime `#7CF25A`, Paper `#F4F7FB`,
  Slate `#9BA6AD`, Preview ribbon `#1668F0`.

## Regenerating assets

Requires `rsvg-convert`, Python 3, Pillow and Liberation Sans Bold:

```sh
rsvg-convert -w 512 -h 512 brand/openxcloud-app-icon.svg -o brand/openxcloud-app-icon-512.png
rsvg-convert -w 80 -h 80 brand/openxcloud-app-icon.svg -o native-app/webos/app/icon.png
rsvg-convert -w 130 -h 130 brand/openxcloud-app-icon.svg -o native-app/webos/app/icon_large.png
rsvg-convert -w 256 -h 256 brand/openxcloud-mark-lime.svg -o native-app/webos/app/logo.png
rsvg-convert -w 1920 -h 1080 brand/openxcloud-splash.svg -o native-app/webos/app/splash.png
python3 -c '
from PIL import Image
p = "native-app/webos/app/splash.png"
im = Image.open(p)
if im.mode != "RGB":
    bg = Image.new("RGB", im.size, (0, 0, 0))
    bg.paste(im.convert("RGBA"), mask=im.convert("RGBA").getchannel("A"))
    bg.save(p, optimize=True)
'
cp brand/openxcloud-app-icon-512.png native-app/tizen/app/icon.png
cp native-app/webos/app/logo.png native-app/tizen/app/logo.png
python3 native-app/tools/render-preview-icon.py
```

## Rules

- Product name: **OpenXCloud**; webOS app id: `io.github.batjeciftci.openxcloud`.
- Do not use Xbox/Microsoft, LG/webOS or Samsung/Tizen names or logos in the app name, icon,
  logo, splash or window title. Compatibility references are nominative only.
- Preview builds carry the diagonal PREVIEW ribbon on every brand surface: icons, in-app
  logo, splash and preview Homebrew manifest icon. Release assets stay unbadged.
- OpenXCloud is an independent, non-commercial hobby and community project, not affiliated
  with or endorsed by Microsoft/Xbox, LG/webOS or Samsung/Tizen.
