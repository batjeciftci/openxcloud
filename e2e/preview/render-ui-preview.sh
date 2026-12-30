#!/bin/bash
# ---------------------------------------------------------------------------------------------
# Deterministic UI preview renderer (host SDL2 only; preview tooling is not shipped).
# Usage: e2e/preview/render-ui-preview.sh [out-dir] [avatar.png] [logo.png] [art-dir]
# Env:   XS_PREVIEW_FONTS (default /usr/share/fonts/truetype/dejavu)
#        XC_APP_VERSION   (optional label override; omitted = "dev")
#        XC_PREVIEW_BUILD=1 and XC_PREVIEW_LABEL (optional) render the preview watermark and,
#        without an explicit logo argument, default to the ribbon logo in e2e/preview/.
# A tracked fixture set under e2e/preview/fixtures is used when no art dir is passed; the
# avatar defaults to <art-dir>/avatar.png so clean checkouts render real fixture art.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
out=${1:-$repo/build/ui-preview}
avatar=${2:-}
if [[ -n ${3:-} ]]; then
    logo=$3
elif [[ ${XC_PREVIEW_BUILD:-0} == 1 ]]; then
    logo=$repo/e2e/preview/logo.png
else
    logo=$repo/platforms/webos/app/logo.png
fi
art=${4:-$repo/e2e/preview/fixtures}
if [[ -z "$avatar" && -n "$art" && -f "$art/avatar.png" ]]; then
    avatar="$art/avatar.png"
fi
fonts=${XS_PREVIEW_FONTS:-/usr/share/fonts/truetype/dejavu}
if [[ ! -d "$fonts" && -d /usr/share/fonts/TTF ]]; then
    fonts=/usr/share/fonts/TTF
fi
cxx=${CXX:-c++}
tmp=${TMPDIR:-$out/tmp}
mkdir -p "$tmp"
bin="$tmp/xcloud-ui-preview"
qr="$tmp/xcloud-qrcodegen.o"

pkg-config --exists sdl2 || { echo "SDL2 development files (pkg-config sdl2) are required" >&2; exit 1; }
cflags=$(pkg-config --cflags sdl2)
libs=$(pkg-config --libs sdl2)
# Remove prior generated outputs so stale/orphan PNG/BMP artifacts cannot survive a rerender.
rm -rf "$out/1080" "$out/720" "$out/png"
find "$out" -maxdepth 1 -type f \( -name '*.png' -o -name '*.bmp' \) -delete 2>/dev/null || true
mkdir -p "$out/1080" "$out/720"

gcc -O2 -isystem "$repo/third_party/qrcodegen/c" -c "$repo/third_party/qrcodegen/c/qrcodegen.c" -o "$qr"
version_define=()
if [[ -n "${XC_APP_VERSION:-}" ]]; then
    version_define=(-DXC_APP_VERSION="\"$XC_APP_VERSION\"")
fi
preview_define=()
if [[ "${XC_PREVIEW_BUILD:-0}" == "1" ]]; then
    preview_define=(-DXC_PREVIEW_BUILD=1)
fi
if [[ -n "${XC_PREVIEW_LABEL:-}" ]]; then
    preview_define+=(-DXC_PREVIEW_LABEL="\"$XC_PREVIEW_LABEL\"")
fi
$cxx -std=c++17 -O2 -Wall -Wextra -DXC_ENABLE_GOOGLE_CAST=1 "${version_define[@]}" "${preview_define[@]}" \
    -I "$repo/packages/core/src" \
    -I "$repo/packages/ui/src" \
    -I "$repo/packages/cast/src" \
    -I "$repo/platforms/android" \
    -isystem "$repo/third_party/stb" -isystem "$repo/third_party/qrcodegen/c" \
    "$repo/platforms/host/ui_preview.cpp" \
    "$repo/packages/ui/src/screens.cpp" \
    "$repo/packages/ui/src/screens_boot.cpp" \
    "$repo/packages/ui/src/screens_shell.cpp" \
    "$repo/packages/ui/src/screens_home.cpp" \
    "$repo/packages/ui/src/screens_detail.cpp" \
    "$repo/packages/ui/src/screens_library.cpp" \
    "$repo/packages/ui/src/screens_consoles.cpp" \
    "$repo/packages/ui/src/screens_settings.cpp" \
    "$repo/packages/ui/src/screens_pairing.cpp" \
    "$repo/packages/ui/src/screens_overlays.cpp" \
    "$repo/packages/ui/src/screens_companion.cpp" \
    "$repo/packages/ui/src/screens_signin.cpp" \
    "$repo/packages/ui/src/ui.cpp" \
    "$repo/packages/ui/src/brand_logo_data.cpp" \
    "$repo/packages/ui/src/fluent_icons_data.cpp" \
    "$repo/packages/ui/src/i18n.cpp" \
    "$repo/platforms/android/adapters/android_touch_gamepad.cpp" \
    "$repo/platforms/android/adapters/android_touch_overlay.cpp" \
    "$repo/packages/core/src/application/update_check.cpp" \
    "$qr" $cflags -o "$bin" $libs

args=("$fonts" "$out/1080" "$avatar" "$logo" "$art" "$repo/platforms/webos/app/logo.png")
"$bin" "${args[@]}" | tee "$out/1080.log"

args720=("$fonts" "$out/720" "$avatar" "$logo" "$art" "$repo/platforms/webos/app/logo.png")
XS_PREVIEW_720=1 "$bin" "${args720[@]}" | tee "$out/720.log"

# Convert the BMP dumps to PNG for visual inspection when ImageMagick is available.
conv=()
if command -v magick >/dev/null 2>&1; then
    conv=(magick)
elif command -v convert >/dev/null 2>&1; then
    conv=(convert)
fi
if [[ ${#conv[@]} -gt 0 ]]; then
    for d in 1080 720; do
        mkdir -p "$out/png/$d"
        for f in "$out/$d"/*.bmp; do
            [[ -e "$f" ]] || continue
            b=$(basename "$f" .bmp)
            "${conv[@]}" "$f" -strip -define png:exclude-chunk=date,time "$out/png/$d/$b.png"
        done
    done
fi
