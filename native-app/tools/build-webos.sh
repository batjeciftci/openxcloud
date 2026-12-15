#!/bin/bash
# Build Xbox Cloud Native for webOS 4.x (ARMv7 EABI5 soft-float), package the IPK, write the
# Homebrew repo manifest (homebrew/apps.json) and copy key deliverables to dist/.
# Usage: tools/build-webos.sh [version]   (default: repository VERSION)
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
version=${1:-$(cat "$here/../VERSION" 2>/dev/null || echo 0.0.0-dev)}
tc=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}
tp=third_party
build=${BUILD_DIR:-build/tv-webos}

if [[ ! -d $tp/libdatachannel || ! -d $tp/ss4s || ! -d $tp/opus || ! -d $tp/sdl2-webos || ! -d $tp/qrcodegen || ! -d $tp/stb ]]; then
    echo "== Fetching third-party dependencies"
    tools/fetch-deps.sh
fi

if [[ ! -f $tp/install-webos/lib/libdatachannel.a || ! -f $tp/install-webos/lib/libopus.a ]]; then
    echo "== Building third-party dependencies for webOS"
    WEBOS_TOOLCHAIN="$tc" tools/build-deps.sh webos
fi

sysroot="$tc/arm-webos-linux-gnueabi/sysroot"
export PKG_CONFIG_SYSROOT_DIR="$sysroot"
export PKG_CONFIG_LIBDIR="$sysroot/usr/lib/pkgconfig:$sysroot/usr/share/pkgconfig"
export PKG_CONFIG_PATH=""

echo "== Configuring ($build)"
cmake -S tv -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_TOOLCHAIN_FILE="$here/cmake/webos-toolchain.cmake" \
    -DWEBOS_TOOLCHAIN="$tc" \
    -DXC_APP_VERSION="$version"

echo "== Building xcloud-native"
cmake --build "$build" --target xcloud-native

echo "== Staging app"
tools/stage-app.sh "$version" xcloud-native

echo "== Packaging IPK"
mkdir -p dist
BUILD_DIR="$build" tools/make-ipk.sh build/stage dist
ipk="dist/io.github.batjeciftci.openxcloud_${version}_arm.ipk"
ls -l "$ipk"
echo "== Homebrew manifest"
tools/make-homebrew.sh "$ipk" homebrew/apps.json

# Copy key deliverables under dist/ so the orchestrator can grab them without hunting in build/.
cp homebrew/apps.json dist/apps.json
cp homebrew/*.manifest.json dist/
cp README.md dist/README.md 2>/dev/null || true

echo "== Done"
if command -v sha256sum >/dev/null 2>&1; then sha256sum "$ipk"; else shasum -a 256 "$ipk"; fi
