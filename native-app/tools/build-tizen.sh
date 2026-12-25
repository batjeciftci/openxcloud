#!/bin/bash
# Build OpenXCloud for Samsung Tizen 5.5+ WebAssembly and package a signed .wgt.
# Usage: tools/build-tizen.sh [version]   (default: repository VERSION)
# Runs inside xc-tizen-build:latest (Samsung Emscripten 1.39.4.7 + Tizen Studio CLI 5.6);
# on a host without emcc/tizen it re-executes itself through Podman with the image.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/.." && pwd)

usage() {
    echo "usage: tools/build-tizen.sh [version]" >&2
    exit 2
}
if [[ ${1:-} == "-h" || ${1:-} == "--help" ]]; then usage; fi

if ! command -v emcc >/dev/null 2>&1 || ! command -v tizen >/dev/null 2>&1; then
    if [[ -z ${XC_TIZEN_IN_CONTAINER:-} ]] && command -v podman >/dev/null 2>&1; then
        if ! podman image exists xc-tizen-build:latest >/dev/null 2>&1; then
            echo "Missing xc-tizen-build:latest; build it with:" >&2
            echo "  podman build -t xc-tizen-build:latest -f native-app/tools/containers/tizen-build.Containerfile native-app/tools/containers" >&2
            exit 1
        fi
        exec podman run --rm -v "$repo:$repo" -w "$here" -e XC_TIZEN_IN_CONTAINER=1 \
            xc-tizen-build:latest "$here/tools/build-tizen.sh" "$@"
    fi
    echo "tools/build-tizen.sh requires the xc-tizen-build:latest container (or Podman)" >&2
    exit 1
fi

cd "$here"
version=${1:-$(cat "$repo/VERSION")}
if [[ ! $version =~ ^[0-9]+(\.[0-9]+)*$ ]]; then
    echo "Invalid version '$version'" >&2
    exit 1
fi

tp=third_party
build=${BUILD_DIR:-build/tizen}
font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
ca_bundle=/etc/ssl/certs/ca-certificates.crt
if [[ ! -f $font ]]; then
    echo "Missing DejaVu font in the container: $font" >&2
    exit 1
fi
if [[ ! -f $ca_bundle ]]; then
    echo "Missing CA bundle in the container: $ca_bundle" >&2
    exit 1
fi

if [[ ! -d $tp/libdatachannel || ! -d $tp/opus || ! -d $tp/stb || ! -d $tp/qrcodegen ]]; then
    tools/fetch-deps.sh
fi

if [[ ! -f $tp/install-tizen/lib/libdatachannel.a || ! -f $tp/install-tizen/lib/libopus.a ]]; then
    echo "== Building Tizen third-party dependencies"
    tools/build-deps.sh tizen
fi

echo "== Configuring ($build)"
cmake -S "$here" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$here/tizen/toolchain.cmake" \
    -DXC_TARGET_PLATFORM=tizen \
    -DXC_APP_VERSION="$version" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DCMAKE_EXE_LINKER_FLAGS_RELEASE="-O2" \
    -DXC_TIZEN_FONT="$font" \
    -DXC_TIZEN_CA_BUNDLE="$ca_bundle"

echo "== Building xcloud-tizen"
cmake --build "$build" --target xcloud-tizen

echo "== Staging web app"
stage="$here/build/stage-tizen"
rm -rf "$stage"
mkdir -p "$stage/licenses"
cp "$here"/tizen/app/* "$stage/"
cp "$build/xcloud-tizen.js" "$build/xcloud-tizen.wasm" "$build/xcloud-tizen.worker.js" "$stage/"
for extra in xcloud-tizen.data xcloud-tizen.js.mem xcloud-tizen.mem; do
    if [[ -f "$build/$extra" ]]; then cp "$build/$extra" "$stage/"; fi
done
cp "$here"/licenses/* "$stage/licenses/"
cp "$here/LICENSE" "$stage/licenses/xcloud-native-LICENSE.txt"
cp "$here/THIRD_PARTY_NOTICES.md" "$stage/"
python3 - "$stage/config.xml" "$version" <<'PY'
import re, sys
path, version = sys.argv[1], sys.argv[2]
text = open(path, encoding="utf-8").read()
text, count = re.subn(r'(<widget\b[^>]*\bversion=")[^"]+(")', r'\g<1>' + version + r'\g<2>', text, count=1)
if count != 1:
    raise SystemExit("config.xml widget version attribute not found")
open(path, "w", encoding="utf-8").write(text)
PY
rm -f "$stage"/*.wgt "$stage"/author-signature.xml "$stage"/signature1.xml "$stage"/.manifest.tmp

echo "== Packaging signed WGT"
mkdir -p dist
out="$here/dist/OpenXCloud_${version}_tizen.wgt"
rm -f "$out" "$here/dist/OpenXCloud.wgt"
tizen package -t wgt -s OpenXCloudDev -o "$here/dist" -- "$stage"
if [[ ! -f $out ]]; then
    # Tizen CLI names the package after the widget name inside the -o directory.
    for candidate in "$here/dist/OpenXCloud.wgt" "$here/dist"/*.wgt; do
        [[ -f $candidate && $candidate != "$out" ]] || continue
        mv "$candidate" "$out"
        break
    done
fi
if [[ ! -f $out ]]; then
    echo "Expected WGT was not created: $out" >&2
    ls -la "$here/dist" "$stage" >&2
    exit 1
fi

echo "== Done"
ls -l "$out"
sha256sum "$out"
