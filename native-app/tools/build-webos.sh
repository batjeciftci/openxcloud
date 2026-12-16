#!/bin/bash
# Build Xbox Cloud Native for webOS 4.x (ARMv7 EABI5 soft-float), package the IPK, write the
# Homebrew repo manifest (homebrew/apps.json) and copy key deliverables to dist/.
# Usage: tools/build-webos.sh [--preview] [version]   (default: repository VERSION)
#   --preview (or PREVIEW_BUILD=1) stages the diagonal PREVIEW icon badge and builds a local
#   preview IPK named ..._<version>-preview_arm.ipk. appinfo/package versions stay numeric
#   because webOS rejects hyphenated prerelease versions. Preview builds do not update
#   Homebrew release manifests. Flags and the version may appear in any order; a legacy
#   <version>-preview argument is accepted and normalized to the numeric version plus preview mode.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"

usage() {
    cat <<'EOF'
Usage: tools/build-webos.sh [--preview] [version]

  version    Numeric webOS appinfo/package version (default: repository VERSION).
  --preview  Build a local preview IPK with the diagonal PREVIEW icon badge. Also enabled by
             PREVIEW_BUILD=1 or a legacy <version>-preview argument (suffix is stripped from
             appinfo/package metadata and kept only in the IPK filename).
  -h, --help Show this help.

Examples:
  tools/build-webos.sh --preview 0.1.11
  tools/build-webos.sh 0.1.11 --preview
  PREVIEW_BUILD=1 tools/build-webos.sh 0.1.11
EOF
}

preview=${PREVIEW_BUILD:-0}
version=""
for arg in "$@"; do
    case "$arg" in
        --preview) preview=1 ;;
        -h|--help) usage; exit 0 ;;
        --*) echo "Unknown option: $arg" >&2; usage >&2; exit 2 ;;
        *)
            if [[ -n $version ]]; then
                echo "Unexpected extra argument: $arg" >&2
                usage >&2
                exit 2
            fi
            version=$arg
            ;;
    esac
done
case "$preview" in
    1|true|TRUE|yes|YES|on|ON) preview=1 ;;
    0|false|FALSE|no|NO|off|OFF|"") preview=0 ;;
    *) echo "PREVIEW_BUILD must be 0 or 1 (got '$preview')" >&2; exit 2 ;;
esac
version=${version:-$(cat "$here/../VERSION" 2>/dev/null || echo 0.0.0-dev)}
if [[ $version == *-preview ]]; then
    version=${version%-preview}
    preview=1
fi
if [[ ! $version =~ ^[0-9]+(\.[0-9]+)*$ ]]; then
    echo "Invalid version '$version': webOS requires a numeric appinfo/package version (e.g. 0.1.11)." >&2
    echo "Use --preview for preview builds; hyphenated prerelease versions are not registered by webOS." >&2
    exit 2
fi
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
cmake -S . -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_TOOLCHAIN_FILE="$here/cmake/webos-toolchain.cmake" \
    -DWEBOS_TOOLCHAIN="$tc" \
    -DXC_APP_VERSION="$version"

echo "== Building xcloud-native"
cmake --build "$build" --target xcloud-native

echo "== Staging app"
if [[ $preview == 1 ]]; then
    tools/stage-app.sh --preview "$version" xcloud-native
else
    tools/stage-app.sh "$version" xcloud-native
fi

echo "== Packaging IPK"
mkdir -p dist
if [[ $preview == 1 ]]; then
    package_dir=$(mktemp -d)
    trap 'rm -rf "$package_dir"' EXIT
    BUILD_DIR="$build" tools/make-ipk.sh build/stage "$package_dir" >/dev/null
    ipk="dist/io.github.batjeciftci.openxcloud_${version}-preview_arm.ipk"
    mv -f "$package_dir/io.github.batjeciftci.openxcloud_${version}_arm.ipk" "$ipk"
else
    BUILD_DIR="$build" tools/make-ipk.sh build/stage dist
    ipk="dist/io.github.batjeciftci.openxcloud_${version}_arm.ipk"
fi
ls -l "$ipk"
if [[ $preview == 1 ]]; then
    echo "== Preview build: skipping Homebrew release manifests"
else
    echo "== Homebrew manifest"
    tools/make-homebrew.sh "$ipk" homebrew/apps.json
    cp homebrew/apps.json dist/apps.json
    cp homebrew/*.manifest.json dist/
fi

# Copy key deliverables under dist/ so the orchestrator can grab them without hunting in build/.
cp README.md dist/README.md 2>/dev/null || true

echo "== Done"
if command -v sha256sum >/dev/null 2>&1; then sha256sum "$ipk"; else shasum -a 256 "$ipk"; fi
