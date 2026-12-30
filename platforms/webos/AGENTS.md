# platforms/webos/AGENTS.md

LG webOS 3.5-11.x native ARMv7 platform group (`xc_platform_webos`, `xcloud-native`).

## Invariants

- **Legacy + modern parity**: support webOS 3.5-4.10 ARMv7 (`ndl-webos4`, NDL v1, 720p30
  cap) and webOS 5+/11.2 (`ndl-webos5`, up to 1080p60). Never regress webOS 4 while
  improving modern TVs.
- **Package & memory bounds**: compressed IPK target `< 5 MB`; `kMaxActiveArtworkTextures = 22`
  (sized for webOS 4 VRAM). Compile out `XC_ENABLE_GOOGLE_CAST=0` and
  `XC_ENABLE_COMPANION_SENDER=0` to keep IPK headroom.
- **No `-O3` on ARM third-party code**: GCC 12.2 hangs in
  `libdatachannel/src/plihandler.cpp`; use `-O2` (`ci/scripts/build-deps.sh` enforces this).
- **IPK `conf/` ownership**: `release/scripts/make-ipk.sh` writes BusyBox-compatible ar/tar
  and ships `conf/` as `root:5000` mode `1770`; never `mkdir conf` manually on a TV.
- **OS-version gates**: set `SDL_HINT_WEBOS_CLOUDGAME_ACTIVE` only on webOS >= 8.3 (never
  webOS 4); in-app Bluetooth2 pairing only on webOS 4.x; raw `/dev/input/eventN` evdev only
  (never require `js0` or fake `/proc/bus/input/devices`).
- **App ID stability**: `io.github.batjeciftci.openxcloud` is the Homebrew update key;
  Preview uses `io.github.batjeciftci.openxcloud.preview` side-by-side.
