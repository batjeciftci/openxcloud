#!/bin/bash
# Deterministic UI preview renderer (host SDL2 only; preview tooling is not shipped).
# Usage: tools/render-ui-preview.sh [out-dir] [avatar.png] [logo.png] [art-dir]
# Env:   XS_PREVIEW_FONTS (default /usr/share/fonts/truetype/dejavu)
#        XC_APP_VERSION   (optional label override; omitted = "dev")
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$here/build/ui-preview}
avatar=${2:-}
logo=${3:-$here/webos/app/logo.png}
art=${4:-}
fonts=${XS_PREVIEW_FONTS:-/usr/share/fonts/truetype/dejavu}
cxx=${CXX:-c++}
tmp=${TMPDIR:-/tmp}
bin="$tmp/xcloud-ui-preview"
qr="$tmp/xcloud-qrcodegen.o"

pkg-config --exists sdl2 || { echo "SDL2 development files (pkg-config sdl2) are required" >&2; exit 1; }
cflags=$(pkg-config --cflags sdl2)
libs=$(pkg-config --libs sdl2)
mkdir -p "$out/1080" "$out/720"

gcc -O2 -isystem "$here/third_party/qrcodegen/c" -c "$here/third_party/qrcodegen/c/qrcodegen.c" -o "$qr"
version_define=()
if [[ -n "${XC_APP_VERSION:-}" ]]; then
    version_define=(-DXC_APP_VERSION="\"$XC_APP_VERSION\"")
fi
$cxx -std=c++17 -O2 -Wall -Wextra "${version_define[@]}" \
    -I "$here" -I "$here/core" -isystem "$here/third_party/stb" -isystem "$here/third_party/qrcodegen/c" \
    "$here/app/preview/ui_preview.cpp" \
    "$here/adapters/ui/sdl/screens.cpp" \
    "$here/adapters/ui/sdl/ui.cpp" \
    "$here/adapters/ui/sdl/i18n.cpp" \
    "$qr" $cflags -o "$bin" $libs

args=("$fonts" "$out/1080")
[[ -n "$avatar" ]] && args+=("$avatar")
[[ -n "$logo" ]] && args+=("$logo")
[[ -n "$art" ]] && args+=("$art")
"$bin" "${args[@]}" | tee "$out/1080.log"

args720=("$fonts" "$out/720")
[[ -n "$avatar" ]] && args720+=("$avatar")
[[ -n "$logo" ]] && args720+=("$logo")
[[ -n "$art" ]] && args720+=("$art")
XS_PREVIEW_720=1 "$bin" "${args720[@]}" | tee "$out/720.log"
