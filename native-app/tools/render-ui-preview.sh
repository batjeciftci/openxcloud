#!/bin/bash
# ---------------------------------------------------------------------------------------------
# Deterministic UI preview renderer (host SDL2 only; preview tooling is not shipped).
# Usage: tools/render-ui-preview.sh [out-dir] [avatar.png] [logo.png] [art-dir]
# Env:   XS_PREVIEW_FONTS (default /usr/share/fonts/truetype/dejavu)
#        XC_APP_VERSION   (optional label override; omitted = "dev")
#        XC_PREVIEW_BUILD=1 and XC_PREVIEW_LABEL (optional) render the preview watermark and,
#        without an explicit logo argument, default to the ribbon logo in tools/preview/.
# A tracked fixture set under tools/preview/fixtures is used when no art dir is passed; the
# avatar defaults to <art-dir>/avatar.png so clean checkouts render real fixture art.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$here/build/ui-preview}
avatar=${2:-}
if [[ -n ${3:-} ]]; then
    logo=$3
elif [[ ${XC_PREVIEW_BUILD:-0} == 1 ]]; then
    logo=$here/tools/preview/logo.png
else
    logo=$here/webos/app/logo.png
fi
art=${4:-$here/tools/preview/fixtures}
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

gcc -O2 -isystem "$here/third_party/qrcodegen/c" -c "$here/third_party/qrcodegen/c/qrcodegen.c" -o "$qr"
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
$cxx -std=c++17 -O2 -Wall -Wextra "${version_define[@]}" "${preview_define[@]}" \
    -I "$here" -I "$here/core" -isystem "$here/third_party/stb" -isystem "$here/third_party/qrcodegen/c" \
    "$here/app/preview/ui_preview.cpp" \
    "$here/adapters/ui/sdl/screens.cpp" \
    "$here/adapters/ui/sdl/screens_boot.cpp" \
    "$here/adapters/ui/sdl/screens_shell.cpp" \
    "$here/adapters/ui/sdl/screens_home.cpp" \
    "$here/adapters/ui/sdl/screens_detail.cpp" \
    "$here/adapters/ui/sdl/screens_library.cpp" \
    "$here/adapters/ui/sdl/screens_consoles.cpp" \
    "$here/adapters/ui/sdl/screens_settings.cpp" \
    "$here/adapters/ui/sdl/screens_pairing.cpp" \
    "$here/adapters/ui/sdl/screens_overlays.cpp" \
    "$here/adapters/ui/sdl/screens_signin.cpp" \
    "$here/adapters/ui/sdl/ui.cpp" \
    "$here/adapters/ui/sdl/i18n.cpp" \
    "$here/core/application/update_check.cpp" \
    "$qr" $cflags -o "$bin" $libs

args=("$fonts" "$out/1080" "$avatar" "$logo" "$art" "$here/webos/app/logo.png")
"$bin" "${args[@]}" | tee "$out/1080.log"

args720=("$fonts" "$out/720" "$avatar" "$logo" "$art" "$here/webos/app/logo.png")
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
            "${conv[@]}" "$f" "$out/png/$d/$b.png"
        done
    done
fi
