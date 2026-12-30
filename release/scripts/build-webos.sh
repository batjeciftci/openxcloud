#!/bin/bash
# Build Xbox Cloud Native for webOS 3.5+ (ARMv7 EABI5 soft-float), package the IPK, write the
# generated Homebrew manifests into dist/ (leaving tracked repo-root homebrew/ untouched) and
# copy the release description there.
# Usage: release/scripts/build-webos.sh [--preview] [version]   (default: repository VERSION)
#   --preview (or PREVIEW_BUILD=1) stages the preview app identity
#   (io.github.batjeciftci.openxcloud.preview, title "OpenXCloud Preview", diagonal PREVIEW
#   ribbon icons/logo/splash), compiles the app with placeholder profile/console identity for PII-free preview
#   screenshots, and builds a local preview IPK. Without an explicit version, previews target
#   the next patch after repository VERSION (for example 0.1.11 -> 0.1.12). appinfo/package
#   versions stay numeric because webOS requires numeric versions; the preview IPK filename
#   and watermark append -preview-YYYYMMDD-HHMMSS (UTC, or PREVIEW_SUFFIX) for uniqueness.
#   Preview builds install side by side with the release app, have their own $HOME/conf data
#   directory, skip Homebrew release manifests and leave release identity/IPK untouched. Flags
#   and the version may appear in any order; a legacy <version>-preview argument is accepted
#   and normalized to the numeric base version plus preview mode.
set -euo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"

usage() {
    cat <<'EOF'
Usage: tools/build-webos.sh [--preview] [version]

  version    Numeric webOS appinfo/package version. Defaults to repository VERSION for release
             builds and to the next patch version for --preview builds.
             An empty positional version argument is rejected with usage instead of falling
             back to a default.
  --preview  Build a local preview IPK that installs side by side with release under app id
             io.github.batjeciftci.openxcloud.preview, title "OpenXCloud Preview", diagonal
             PREVIEW ribbon icons/logo/splash and placeholder profile/console identity for
             PII-free preview screenshots; its own $HOME/conf holds separate tokens/settings.
             appinfo/package metadata keeps the numeric version while the IPK filename and watermark use
             <version>-preview-YYYYMMDD-HHMMSS (UTC; PREVIEW_SUFFIX overrides the suffix).
             Also enabled by PREVIEW_BUILD=1 or a legacy <version>-preview argument.
             Preview builds skip Homebrew manifest generation and leave release manifests
             untouched.
  -h, --help Show this help.

Examples:
  tools/build-webos.sh --preview
  tools/build-webos.sh --preview 0.1.11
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
            if [[ -z $arg ]]; then
                echo "Invalid version: empty positional argument; omit version to use the repository VERSION (or the next patch for preview) or pass a numeric version like 0.1.11." >&2
                usage >&2
                exit 2
            fi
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
repo_version=$(cat "$here/VERSION" 2>/dev/null || echo 0.0.0-dev)
if [[ $version == *-preview* ]]; then
    version=${version%%-preview*}
    preview=1
fi
if [[ $preview == 1 ]]; then
    if [[ -z $version ]]; then
        if [[ ! $repo_version =~ ^[0-9]+(\.[0-9]+)*$ ]]; then
            echo "Cannot derive next preview version: repository VERSION '$repo_version' is not numeric." >&2
            exit 2
        fi
        IFS=. read -r -a version_parts <<< "$repo_version"
        version_parts[${#version_parts[@]}-1]=$((10#${version_parts[${#version_parts[@]}-1]} + 1))
        version=${version_parts[0]}
        for ((i = 1; i < ${#version_parts[@]}; i++)); do
            version+=".${version_parts[i]}"
        done
    fi
else
    version=${version:-$repo_version}
fi
if [[ ! $version =~ ^[0-9]+(\.[0-9]+)*$ ]]; then
    echo "Invalid version '$version': webOS requires a numeric appinfo/package version (e.g. 0.1.11)." >&2
    echo "Use --preview for preview builds; hyphenated prerelease versions are not registered by webOS." >&2
    exit 2
fi
preview_label=""
if [[ $preview == 1 ]]; then
    preview_suffix=${PREVIEW_SUFFIX:-preview-$(date -u +%Y%m%d-%H%M%S)}
    if [[ ! $preview_suffix =~ ^[A-Za-z0-9._-]+$ ]]; then
        echo "Invalid PREVIEW_SUFFIX '$preview_suffix': use only letters, digits, '.', '_' and '-'." >&2
        exit 2
    fi
    preview_label="${version}-${preview_suffix}"
fi
tc=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}
tp=third_party
build=${BUILD_DIR:-build/tv-webos}

if [[ ! -d $tp/libdatachannel || ! -d $tp/ss4s || ! -d $tp/opus || ! -d $tp/sdl2-webos || ! -d $tp/qrcodegen || ! -d $tp/stb ]]; then
    echo "== Fetching third-party dependencies"
    ci/scripts/fetch-deps.sh
fi

deps_flags="-O2 -DNDEBUG"
common_patches_sha=$(cd "$here/ci/patches" && (command -v sha256sum >/dev/null 2>&1 && sha256sum -- *.patch | LC_ALL=C sort | sha256sum || shasum -a 256 -- *.patch | LC_ALL=C sort | shasum -a 256) | cut -d' ' -f1)
if [[ ! -f $tp/install-webos/lib/libdatachannel.a || ! -f $tp/install-webos/lib/libopus.a ||
      "$(cat "$tp/install-webos/.xc-deps-flags" 2>/dev/null || true)" != "$deps_flags" ||
      "$(cat "$tp/install-webos/.xc-common-patches-sha" 2>/dev/null || true)" != "$common_patches_sha" ]]; then
    echo "== Building third-party dependencies for webOS"
    WEBOS_TOOLCHAIN="$tc" ci/scripts/build-deps.sh webos
fi

sysroot="$tc/arm-webos-linux-gnueabi/sysroot"
export PKG_CONFIG_SYSROOT_DIR="$sysroot"
export PKG_CONFIG_LIBDIR="$sysroot/usr/lib/pkgconfig:$sysroot/usr/share/pkgconfig"
export PKG_CONFIG_PATH=""

echo "== Configuring ($build)"
if [[ ${XC_USE_CCACHE:-} == 1 ]] && command -v ccache >/dev/null 2>&1; then
    ccache_cmake_args=(
        -DCMAKE_C_COMPILER_LAUNCHER=ccache
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
    )
    ccache_flag=on
elif [[ ${XC_USE_CCACHE:-} == 0 ]]; then
    ccache_cmake_args=(
        -UCMAKE_C_COMPILER_LAUNCHER
        -UCMAKE_CXX_COMPILER_LAUNCHER
        -DXC_USE_CCACHE=OFF
    )
    ccache_flag=off
else
    ccache_cmake_args=(
        -UCMAKE_C_COMPILER_LAUNCHER
        -UCMAKE_CXX_COMPILER_LAUNCHER
    )
    ccache_flag=auto
fi
config_key="$version|$preview|$preview_label|$tc|Release|-O2|$ccache_flag"
if [[ -f "$build/build.ninja" && -f "$build/CMakeCache.txt" &&
      "$(cat "$build/.xc-build-config" 2>/dev/null || true)" == "$config_key" ]]; then
    echo "== Reusing configured build ($build)"
else
    cmake -S . -B "$build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" \
        -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
        -DCMAKE_TOOLCHAIN_FILE="$here/platforms/webos/toolchain.cmake" \
        -DXC_TARGET_PLATFORM=webos \
        -DWEBOS_TOOLCHAIN="$tc" \
        -DXC_APP_VERSION="$version" \
        -DXC_PREVIEW_BUILD="$preview" \
        -DXC_PREVIEW_LABEL="$preview_label" \
        "${ccache_cmake_args[@]}"
    printf '%s\n' "$config_key" > "$build/.xc-build-config"
fi

echo "== Building xcloud-native"
cmake --build "$build" --target xcloud-native

echo "== Staging app"
if [[ $preview == 1 ]]; then
    release/scripts/stage-app.sh --preview "$version" xcloud-native
else
    release/scripts/stage-app.sh "$version" xcloud-native
fi

echo "== Packaging IPK"
mkdir -p dist
if [[ $preview == 1 ]]; then
    package_dir=$(mktemp -d)
    trap 'rm -rf "$package_dir"' EXIT
    pkg=$(BUILD_DIR="$build" release/scripts/make-ipk.sh build/stage "$package_dir")
    ipk="dist/io.github.batjeciftci.openxcloud.preview_${preview_label}_arm.ipk"
    mv -f "$pkg" "$ipk"
else
    pkg=$(BUILD_DIR="$build" release/scripts/make-ipk.sh build/stage dist)
    ipk="dist/$(basename "$pkg")"
fi
ls -l "$ipk"
if [[ $preview == 1 ]]; then
    echo "== Preview build: skipping Homebrew release manifests"
else
    echo "== Homebrew manifest"
    description="$here/homebrew/full_description.html"
    if [[ ! -f $description ]]; then
        echo "Missing Homebrew full description asset $description" >&2
        exit 1
    fi
    release/scripts/make-homebrew.sh "$ipk" dist/apps.json
    cp "$description" dist/full_description.html
fi

echo "== Done"
if command -v sha256sum >/dev/null 2>&1; then sha256sum "$ipk"; else shasum -a 256 "$ipk"; fi
