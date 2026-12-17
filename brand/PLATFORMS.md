# OpenXCloud brand across platforms

OpenXCloud is one product identity, not a per-platform brand. The mark, palette, wordmark
and tagline in this folder are the master assets for every target; platform trees only
adapt packaging sizes and store metadata.

## Positionline

- Product name: **OpenXCloud** (one word, `O` and `X` and `C` capitals, lower-case
  `openxcloud` only in package/repo/binary names).
- Positioning: **independent, non-commercial hobby/community project** to maximize native
  performance on all smart TVs and devices, including keeping older/less powerful hardware
  usable. It is not part of, affiliated with,
  endorsed by or sponsored by Microsoft/Xbox, LG/webOS or Samsung/Tizen; never market it
  as an official Xbox/Microsoft product or an Xbox service component.
- Tagline: **CLOUD GAMING, NATIVELY** (platform-neutral; do not append a platform name).
- Brief description: "Native cloud and console streaming client for smart TVs" —
  mention the platform only in platform-specific store/package metadata.
- Trademark line: "Independent community project. Not affiliated with or endorsed by
  Microsoft/Xbox, LG/webOS or Samsung/Tizen." Never combine the mark with those logos;
  compatibility references in docs/release notes are nominative only.

## Platform matrix

| Target | Status | App identity / package | Assets |
|---|---|---|---|
| LG webOS (ARMv7, webOS 4+) | First release target | `io.github.batjeciftci.openxcloud`, title `OpenXCloud` | `native-app/webos/app/`: `icon.png` 80 px, `icon_large.png` 130 px, `logo.png` 256 px transparent lime mark, `splash.png` 1920×1080, `appinfo.json` `iconColor: #0B1115` |
| Samsung Tizen | Planned | Same product name; package id decided when the Tizen adapter is added | Generate from `brand/` master SVGs into the Tizen tree (e.g. `tizen/`); no webOS paths in shared brand copy |
| Android TV / Android | Planned | Same product name; application id decided with the Android adapter | Generate from `brand/` master SVGs into the Android tree |
| Desktop host | Development/test only, not shipped | Host CLI/preview — no consumer branding | — |

Future platform trees may carry their own `brand/` copy only if it is a generated mirror of
this master folder; fix the master first, then regenerate platform assets.

## Asset rules for new platforms

1. Take the mark from `openxcloud-mark-lime.svg` (dark backgrounds) or
   `openxcloud-mark.svg` (light backgrounds). Do not redraw it.
2. App icon: Ink `#0B1115` rounded tile + Signal Lime `#7CF25A` mark, matching
   `openxcloud-app-icon.svg`; adjust corner radius only to the platform's icon mask.
3. Splash: use `openxcloud-splash.svg` as the layout/colour source with the tagline
   `CLOUD GAMING, NATIVELY`. Do not replace it with a platform-specific slogan.
4. Keep the palette (`#0B1115`, `#7CF25A`, `#F4F7FB`, `#9BA6AD`) and the
   `OPEN` + Lime `X` + `CLOUD` wordmark treatment.
5. Platform store descriptions may say "for webOS", "for Tizen", etc.; the logo, splash
   and in-app About/title stay platform-neutral.
6. Screenshots and store art must not show tokens, account names/emails, account IDs, private
   IPs, MAC/Bluetooth addresses, serials/session IDs, personal console names or personal avatar
   photos. Follow `docs/DIAGNOSTICS.md` for the real-data capture, PII and third-party imagery
   policy; do not use game logos as project branding.
