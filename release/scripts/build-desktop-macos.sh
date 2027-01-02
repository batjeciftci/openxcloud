#!/bin/bash
# Build native OpenXCloud for macOS (arm64 / x86_64) as a self-contained OpenXCloud.app
# bundle with rewritten @executable_path/../Frameworks dylibs, CA bundle, fonts, icon, and
# bottom-up ad-hoc code signature, outputting dist/OpenXCloud_<version>_macos_<arch>.zip.
# Usage: release/scripts/build-desktop-macos.sh [--preview] [--arch arm64|x86_64] [version]
set -euo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"

usage() {
    cat <<'EOF'
Usage: release/scripts/build-desktop-macos.sh [--preview] [--arch arm64|x86_64] [version]

  version           App version string (default: repository VERSION).
  --preview         Compile with XC_PREVIEW_BUILD=1 (placeholder identity and watermark).
  --arch <arch>     Target macOS architecture: arm64 or x86_64 (default: host uname -m).
  -h, --help        Show this help.

Environment overrides:
  BUILD_DIR         CMake build directory (default: build/desktop-macos-release)
  XC_USE_CCACHE     Set to 1 or 0 to control ccache launcher
EOF
}

preview=${PREVIEW_BUILD:-0}
arch=$(uname -m)
version=""
while (($# > 0)); do
    case "$1" in
        --preview) preview=1; shift ;;
        --arch)
            if (($# < 2)); then
                echo "--arch requires a value (arm64 or x86_64)" >&2
                exit 2
            fi
            arch=$2
            shift 2
            ;;
        -h|--help) usage; exit 0 ;;
        --*) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
        *)
            if [[ -z $1 ]]; then
                echo "Invalid empty version argument" >&2
                exit 2
            fi
            if [[ -n $version ]]; then
                echo "Unexpected extra argument: $1" >&2
                exit 2
            fi
            version=$1
            shift
            ;;
    esac
done

case "$arch" in
    arm64|x86_64) ;;
    *) echo "Unsupported macOS arch: $arch (expected arm64 or x86_64)" >&2; exit 2 ;;
esac

repo_version=$(cat "$here/VERSION" 2>/dev/null || echo 0.0.0-dev)
version=${version:-$repo_version}
deploy_target=${MACOSX_DEPLOYMENT_TARGET:-12.0}

# Discover Homebrew prefix and keg-only OpenSSL / curl paths for pkg-config & CMake.
brew_prefix=""
if command -v brew >/dev/null 2>&1; then
    brew_prefix=$(brew --prefix)
elif [[ -d /opt/homebrew ]]; then
    brew_prefix=/opt/homebrew
elif [[ -d /usr/local ]]; then
    brew_prefix=/usr/local
fi

cmake_prefix_paths=()
pkg_paths=()
openssl_root=""
if [[ -n $brew_prefix ]]; then
    cmake_prefix_paths+=("$brew_prefix")
    pkg_paths+=("$brew_prefix/lib/pkgconfig" "$brew_prefix/share/pkgconfig")
    for keg in openssl@3 curl; do
        if [[ -d "$brew_prefix/opt/$keg" ]]; then
            cmake_prefix_paths+=("$brew_prefix/opt/$keg")
            if [[ -d "$brew_prefix/opt/$keg/lib/pkgconfig" ]]; then
                pkg_paths+=("$brew_prefix/opt/$keg/lib/pkgconfig")
            fi
        fi
    done
    if [[ -d "$brew_prefix/opt/openssl@3" ]]; then
        openssl_root="$brew_prefix/opt/openssl@3"
        export OPENSSL_ROOT_DIR="$openssl_root"
    fi
fi
if ((${#pkg_paths[@]} > 0)); then
    joined_pkg=$(IFS=:; echo "${pkg_paths[*]}")
    export PKG_CONFIG_PATH="${joined_pkg}${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi
# Unix ENV{CMAKE_PREFIX_PATH} uses ':' separators; -DCMAKE_PREFIX_PATH CLI arg uses ';'.
cmake_prefix_env=""
cmake_prefix_cli=""
if ((${#cmake_prefix_paths[@]} > 0)); then
    cmake_prefix_env=$(IFS=:; echo "${cmake_prefix_paths[*]}")
    cmake_prefix_cli=$(IFS=';'; echo "${cmake_prefix_paths[*]}")
fi

tp=third_party
build=${BUILD_DIR:-build/desktop-macos-release}

if [[ ! -d $tp/libdatachannel || ! -d $tp/qrcodegen || ! -d $tp/stb ]]; then
    echo "== Fetching third-party dependencies"
    ci/scripts/fetch-deps.sh
fi
if [[ ! -f $tp/install-host/lib/libdatachannel.a ]]; then
    echo "== Building host third-party dependencies (macOS $arch)"
    CMAKE_PREFIX_PATH="${cmake_prefix_env}" \
    OPENSSL_ROOT_DIR="${openssl_root}" \
    MACOSX_DEPLOYMENT_TARGET="$deploy_target" \
        ci/scripts/build-deps.sh host
fi

if [[ ${XC_USE_CCACHE:-} == 1 ]] && command -v ccache >/dev/null 2>&1; then
    ccache_cmake_args=(
        -DCMAKE_C_COMPILER_LAUNCHER=ccache
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
    )
elif [[ ${XC_USE_CCACHE:-} == 0 ]]; then
    ccache_cmake_args=(
        -UCMAKE_C_COMPILER_LAUNCHER
        -UCMAKE_CXX_COMPILER_LAUNCHER
        -DXC_USE_CCACHE=OFF
    )
else
    ccache_cmake_args=(
        -UCMAKE_C_COMPILER_LAUNCHER
        -UCMAKE_CXX_COMPILER_LAUNCHER
    )
fi

preview_flag=OFF
if [[ $preview == 1 ]]; then
    preview_flag=ON
fi

echo "== Configuring macOS desktop build ($build, arch=$arch, version=$version)"
cmake -S . -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$deploy_target" \
    ${cmake_prefix_cli:+-DCMAKE_PREFIX_PATH="$cmake_prefix_cli"} \
    ${openssl_root:+-DOPENSSL_ROOT_DIR="$openssl_root"} \
    -DXC_TARGET_PLATFORM=desktop \
    -DXC_APP_VERSION="$version" \
    -DXC_PREVIEW_BUILD="$preview_flag" \
    -DXC_WERROR=ON \
    "${ccache_cmake_args[@]}"

jobs=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
echo "== Building openxcloud-desktop"
cmake --build "$build" --target openxcloud-desktop -j"$jobs"

bin="$build/platforms/desktop/openxcloud-desktop"
if [[ ! -x $bin ]]; then
    echo "Expected built binary at $bin" >&2
    exit 1
fi

find_first_file() {
    local p
    for p in "$@"; do
        if [[ -r "$p" && -f "$p" ]]; then
            printf '%s\n' "$p"
            return 0
        fi
    done
    return 1
}

font_regular=$(find_first_file \
    "$HOME/Library/Fonts/DejaVuSans.ttf" \
    /Library/Fonts/DejaVuSans.ttf \
    "${brew_prefix:+$brew_prefix/share/fonts/DejaVuSans.ttf}" \
    /usr/share/fonts/TTF/DejaVuSans.ttf || true)
font_bold=$(find_first_file \
    "$HOME/Library/Fonts/DejaVuSans-Bold.ttf" \
    /Library/Fonts/DejaVuSans-Bold.ttf \
    "${brew_prefix:+$brew_prefix/share/fonts/DejaVuSans-Bold.ttf}" \
    /usr/share/fonts/TTF/DejaVuSans-Bold.ttf || true)
ca_bundle=$(find_first_file \
    "${brew_prefix:+$brew_prefix/etc/ca-certificates/cert.pem}" \
    "${brew_prefix:+$brew_prefix/etc/openssl@3/cert.pem}" \
    /etc/ssl/cert.pem || true)

if [[ -z $font_regular ]]; then
    echo "Missing DejaVuSans.ttf (install via: brew install --cask font-dejavu)" >&2
    exit 1
fi
if [[ -z $ca_bundle ]]; then
    echo "Missing CA bundle (/etc/ssl/cert.pem)" >&2
    exit 1
fi

app_bundle="$build/OpenXCloud.app"
rm -rf "$app_bundle"
mkdir -p \
    "$app_bundle/Contents/MacOS" \
    "$app_bundle/Contents/Frameworks" \
    "$app_bundle/Contents/Resources/fonts"

cp "$bin" "$app_bundle/Contents/MacOS/openxcloud-desktop"
chmod 755 "$app_bundle/Contents/MacOS/openxcloud-desktop"

cp "$here/brand/openxcloud-logo.png" "$app_bundle/Contents/Resources/logo.png"
cp "$here/brand/openxcloud-app-icon-512.png" "$app_bundle/Contents/Resources/icon.png"
cp "$ca_bundle" "$app_bundle/Contents/Resources/ca-certificates.crt"
cp "$font_regular" "$app_bundle/Contents/Resources/fonts/DejaVuSans.ttf"
if [[ -n $font_bold ]]; then
    cp "$font_bold" "$app_bundle/Contents/Resources/fonts/DejaVuSans-Bold.ttf"
fi

# Generate macOS AppIcon.icns from the 512px PNG icon when sips + iconutil are available.
if command -v sips >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
    iconset="$build/AppIcon.iconset"
    rm -rf "$iconset"
    mkdir -p "$iconset"
    src_icon="$here/brand/openxcloud-app-icon-512.png"
    for sz in 16 32 128 256 512; do
        sips -z "$sz" "$sz" "$src_icon" --out "$iconset/icon_${sz}x${sz}.png" >/dev/null
        if ((sz <= 256)); then
            sz2=$((sz * 2))
            sips -z "$sz2" "$sz2" "$src_icon" --out "$iconset/icon_${sz}x${sz}@2x.png" >/dev/null
        fi
    done
    iconutil -c icns "$iconset" -o "$app_bundle/Contents/Resources/AppIcon.icns"
fi

cat > "$app_bundle/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>OpenXCloud</string>
    <key>CFBundleExecutable</key>
    <string>openxcloud-desktop</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>CFBundleIdentifier</key>
    <string>io.github.batjeciftci.openxcloud</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>OpenXCloud</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>${version}</string>
    <key>CFBundleVersion</key>
    <string>${version}</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>LSMinimumSystemVersion</key>
    <string>${deploy_target}</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
EOF

echo "== Bundling non-system dylibs into OpenXCloud.app/Contents/Frameworks"
frameworks_dir="$app_bundle/Contents/Frameworks"
exe_path="$app_bundle/Contents/MacOS/openxcloud-desktop"

extract_rpaths() {
    local target="$1"
    otool -l "$target" | awk '
        /cmd LC_RPATH/ { in_rpath = 1; next }
        in_rpath && /path / {
            sub(/^[[:space:]]*path /, "", $0)
            sub(/ \(offset .*\)$/, "", $0)
            print $0
            in_rpath = 0
        }
    '
}

resolve_dep_path() {
    local dep="$1"
    local owner_bin="$2"
    local orig_dir="$3"
    local rel dir cand rpath expanded

    if [[ "$dep" == @loader_path/* ]]; then
        rel="${dep#@loader_path/}"
        cand="$orig_dir/$rel"
        if [[ -f "$cand" ]]; then
            printf '%s\n' "$cand"
            return 0
        fi
        return 1
    elif [[ "$dep" == @rpath/* ]]; then
        rel="${dep#@rpath/}"
        while IFS= read -r rpath; do
            [[ -n $rpath ]] || continue
            expanded="${rpath//@loader_path/$orig_dir}"
            expanded="${expanded//@executable_path/$app_bundle/Contents/MacOS}"
            if [[ -f "$expanded/$rel" ]]; then
                printf '%s\n' "$expanded/$rel"
                return 0
            fi
        done < <(extract_rpaths "$owner_bin")

        for dir in "$orig_dir" "$brew_prefix/lib" "$brew_prefix/opt/openssl@3/lib" "$brew_prefix/opt/curl/lib"; do
            if [[ -n $dir && -f "$dir/$rel" ]]; then
                printf '%s\n' "$dir/$rel"
                return 0
            fi
        done
        if [[ -n $brew_prefix && -d "$brew_prefix/opt" ]]; then
            for dir in "$brew_prefix"/opt/*/lib; do
                if [[ -f "$dir/$rel" ]]; then
                    printf '%s\n' "$dir/$rel"
                    return 0
                fi
            done
        fi
        return 1
    elif [[ -f "$dep" ]]; then
        printf '%s\n' "$dep"
        return 0
    fi
    return 1
}

bundle_macho() {
    local target="$1"
    local orig_dir="$2"
    local target_base dep resolved base dst next_orig_dir
    target_base=$(basename "$target")

    while IFS= read -r dep; do
        [[ -n $dep ]] || continue
        case "$dep" in
            /System/Library/*|/usr/lib/*|@executable_path/*) continue ;;
        esac
        if [[ "$(basename "$dep")" == "$target_base" ]]; then
            continue
        fi
        resolved=$(resolve_dep_path "$dep" "$target" "$orig_dir" || true)
        if [[ -z $resolved || ! -f $resolved ]]; then
            echo "ERROR: unable to resolve non-system dylib $dep referenced by $target (orig_dir=$orig_dir)" >&2
            exit 1
        fi
        base=$(basename "$resolved")
        dst="$frameworks_dir/$base"
        if [[ ! -f "$dst" ]]; then
            cp -L "$resolved" "$dst"
            chmod 755 "$dst"
            install_name_tool -id "@executable_path/../Frameworks/$base" "$dst"
            next_orig_dir=$(cd "$(dirname "$resolved")" && pwd -P)
            bundle_macho "$dst" "$next_orig_dir"
        fi
        install_name_tool -change "$dep" "@executable_path/../Frameworks/$base" "$target"
    done < <(otool -L "$target" | tail -n +2 | awk '{print $1}')
}

bundle_macho "$exe_path" "$(cd "$(dirname "$bin")" && pwd -P)"

# Fail-closed post-bundle verification: zero external Homebrew, @rpath, or @loader_path refs.
echo "== Verifying bundled Mach-O dependency closure"
bundled_count=0
shopt -s nullglob
macho_targets=("$exe_path" "$frameworks_dir"/*.dylib)
shopt -u nullglob
for m in "${macho_targets[@]}"; do
    if [[ "$m" == *.dylib ]]; then
        bundled_count=$((bundled_count + 1))
    fi
    while IFS= read -r dep; do
        [[ -n $dep ]] || continue
        case "$dep" in
            /System/Library/*|/usr/lib/*|@executable_path/../Frameworks/*) ;;
            *)
                echo "ERROR: unrewritten or external dependency in $m: $dep" >&2
                exit 1
                ;;
        esac
    done < <(otool -L "$m" | tail -n +2 | awk '{print $1}')
done
if ((bundled_count == 0)); then
    echo "ERROR: no runtime dylibs were bundled into $frameworks_dir" >&2
    exit 1
fi
echo "== Verified $bundled_count bundled dylib(s) in $frameworks_dir"

# Bottom-up ad-hoc signing (avoiding deprecated codesign --deep) so Apple Silicon macOS executes cleanly.
echo "== Ad-hoc signing OpenXCloud.app (bottom-up)"
shopt -s nullglob
for dylib in "$frameworks_dir"/*.dylib; do
    codesign --force --sign - "$dylib"
done
shopt -u nullglob
codesign --force --sign - "$exe_path"
codesign --force --sign - "$app_bundle"

# Smoke test the signed bundle executable directly.
echo "== Smoke-testing OpenXCloud.app binary"
ver_out=$("$exe_path" --version)
echo "  $ver_out"
if [[ "$ver_out" != *"OpenXCloud ${version}"* ]]; then
    echo "ERROR: unexpected --version output: $ver_out" >&2
    exit 1
fi
"$exe_path" --help >/dev/null

mkdir -p "$here/dist"
zip_path="$here/dist/OpenXCloud_${version}_macos_${arch}.zip"
rm -f "$zip_path"
ditto -c -k --sequesterRsrc --keepParent "$app_bundle" "$zip_path"
echo "== Built macOS app bundle archive: $zip_path"
shasum -a 256 "$zip_path"
