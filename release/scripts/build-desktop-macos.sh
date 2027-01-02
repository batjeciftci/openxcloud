#!/bin/bash
# Build native OpenXCloud for macOS (arm64 / x86_64) as a self-contained OpenXCloud.app
# bundle with static OpenSSL 3.5.10 + static curl 8.12.1, rewritten
# @executable_path/../Frameworks dylibs, CA bundle, fonts, icon, fail-closed Mach-O minos
# and dependency closure verification, and bottom-up ad-hoc code signature, outputting
# dist/OpenXCloud_<version>_macos_<arch>.zip.
# Usage: release/scripts/build-desktop-macos.sh [--preview] [--deps-only] [--arch arm64|x86_64] [version]
set -euo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"

usage() {
    cat <<'EOF'
Usage: release/scripts/build-desktop-macos.sh [--preview] [--deps-only] [--arch arm64|x86_64] [version]

  version           App version string (default: repository VERSION).
  --preview         Compile with XC_PREVIEW_BUILD=1 (placeholder identity and watermark).
  --deps-only       Fetch and build third_party/install-host macOS dependencies, then exit.
  --arch <arch>     Target macOS architecture: arm64 or x86_64 (default: host uname -m).
  -h, --help        Show this help.

Environment overrides:
  BUILD_DIR                 CMake build directory (default: build/desktop-macos-release)
  MACOSX_DEPLOYMENT_TARGET  Deployment target (default: 10.14 for x86_64, 11.0 for arm64)
  XC_USE_CCACHE             Set to 1 or 0 to control ccache launcher
EOF
}

preview=${PREVIEW_BUILD:-0}
deps_only=0
arch=$(uname -m)
version=""
while (($# > 0)); do
    case "$1" in
        --preview) preview=1; shift ;;
        --deps-only) deps_only=1; shift ;;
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
    arm64) default_deploy_target="11.0" ;;
    x86_64) default_deploy_target="10.14" ;;
    *) echo "Unsupported macOS arch: $arch (expected arm64 or x86_64)" >&2; exit 2 ;;
esac

repo_version=$(cat "$here/VERSION" 2>/dev/null || echo 0.0.0-dev)
version=${version:-$repo_version}
deploy_target=${MACOSX_DEPLOYMENT_TARGET:-$default_deploy_target}
export MACOSX_DEPLOYMENT_TARGET="$deploy_target"
jobs=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)

# Discover Homebrew prefix ONLY as a fallback for locating a CA bundle or DejaVu fonts if
# system/self-built paths are absent; never add Homebrew to CMAKE_PREFIX_PATH or PKG_CONFIG_PATH
# so OpenSSL, curl, SDL2, Opus, FFmpeg, and libdatachannel stay strictly pinned to $deploy_target.
brew_prefix=""
if command -v brew >/dev/null 2>&1; then
    brew_prefix=$(brew --prefix)
elif [[ -d /opt/homebrew ]]; then
    brew_prefix=/opt/homebrew
elif [[ -d /usr/local ]]; then
    brew_prefix=/usr/local
fi

tp="$here/third_party"
install_prefix="$tp/install-host"
build=${BUILD_DIR:-build/desktop-macos-release}

# Sanitize ambient compiler/linker search paths so runner or Homebrew /usr/local headers
# never shadow our self-built static OpenSSL 3.5.10 / curl 8.12.1 headers in $install_prefix.
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH OBJC_INCLUDE_PATH LIBRARY_PATH CPPFLAGS

export OPENSSL_ROOT_DIR="$install_prefix"
export PKG_CONFIG_PATH="$install_prefix/lib/pkgconfig:$install_prefix/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake_prefix_env="$install_prefix"
cmake_prefix_cli="$install_prefix"

OPENSSL_URL="https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz"
OPENSSL_SHA256="809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03"
CURL_URL="https://github.com/curl/curl/releases/download/curl-8_12_1/curl-8.12.1.tar.gz"
CURL_SHA256="7b40ea64947e0b440716a4d7f0b7aa56230a5341c8377d7b609649d4aea8dbcf"
SDL2_URL="https://github.com/libsdl-org/SDL/releases/download/release-2.30.12/SDL2-2.30.12.tar.gz"
SDL2_SHA256="ac356ea55e8b9dd0b2d1fa27da40ef7e238267ccf9324704850d5d47375b48ea"
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz"
FFMPEG_SHA256="733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1"
DEJAVU_URL="https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.tar.bz2"
DEJAVU_SHA256="fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7"

verify_file_sha256() {
    local file="$1"
    local expected="$2"
    local actual=""
    if command -v shasum >/dev/null 2>&1; then
        actual=$(shasum -a 256 "$file" | awk '{print $1}')
    elif command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum "$file" | awk '{print $1}')
    else
        echo "ERROR: neither shasum nor sha256sum is available to verify $file" >&2
        return 1
    fi
    if [[ "$actual" != "$expected" ]]; then
        echo "ERROR: SHA-256 mismatch for $file (expected $expected, got $actual)" >&2
        return 1
    fi
}

fetch_verified_tarball() {
    local url="$1"
    local expected_sha256="$2"
    local dest_dir="$3"
    local tar_flags="$4"
    local tmp_archive
    mkdir -p "$tp"
    tmp_archive=$(mktemp "${tp}/.download.XXXXXX")
    if ! curl -fsSL -o "$tmp_archive" "$url"; then
        rm -f "$tmp_archive"
        echo "ERROR: failed to download $url" >&2
        return 1
    fi
    if ! verify_file_sha256 "$tmp_archive" "$expected_sha256"; then
        rm -f "$tmp_archive"
        return 1
    fi
    mkdir -p "$dest_dir"
    if ! tar "$tar_flags" "$tmp_archive" --strip-components=1 -C "$dest_dir"; then
        rm -f "$tmp_archive"
        echo "ERROR: failed to extract $url" >&2
        return 1
    fi
    rm -f "$tmp_archive"
}

build_macos_deps() {
    if [[ ! -d $tp/libdatachannel || ! -d $tp/opus || ! -d $tp/qrcodegen || ! -d $tp/stb ]]; then
        echo "== Fetching third-party dependencies"
        ci/scripts/fetch-deps.sh
    fi
    if [[ ! -f $install_prefix/lib/libssl.a || ! -f $install_prefix/lib/libcrypto.a ]]; then
        echo "== Fetching & building static OpenSSL 3.5.10 LTS (macOS $arch, target=$deploy_target)"
        rm -f "$install_prefix/lib/libcurl.a" "$install_prefix/lib/libdatachannel.a"
        local ssl_src="$tp/openssl-macos-src"
        rm -rf "$ssl_src"
        fetch_verified_tarball "$OPENSSL_URL" "$OPENSSL_SHA256" "$ssl_src" xzf
        local ssl_target="darwin64-x86_64-cc"
        if [[ $arch == arm64 ]]; then
            ssl_target="darwin64-arm64-cc"
        fi
        (
            cd "$ssl_src"
            MACOSX_DEPLOYMENT_TARGET="$deploy_target" \
            ./Configure "$ssl_target" \
                "-mmacosx-version-min=${deploy_target}" \
                no-shared no-tests no-ui-console no-docs no-legacy no-quic no-comp \
                --prefix="$install_prefix" --libdir=lib
            make -j"$jobs" build_libs
            make install_dev
        )
        if ! grep -q 'OPENSSL_NO_UI_CONSOLE' "$install_prefix/include/openssl/configuration.h"; then
            echo "ERROR: $install_prefix/include/openssl/configuration.h missing OPENSSL_NO_UI_CONSOLE" >&2
            exit 1
        fi
        rm -rf "$ssl_src"
    fi
    if [[ ! -f $install_prefix/lib/libcurl.a || ! -f $install_prefix/lib/cmake/CURL/CURLConfig.cmake ]]; then
        echo "== Fetching & building static curl 8.12.1 (macOS $arch, target=$deploy_target)"
        local curl_src="$tp/curl-macos-src"
        rm -rf "$curl_src"
        fetch_verified_tarball "$CURL_URL" "$CURL_SHA256" "$curl_src" xzf
        cmake -S "$curl_src" -B "$curl_src/build" -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_OSX_ARCHITECTURES="$arch" \
            -DCMAKE_OSX_DEPLOYMENT_TARGET="$deploy_target" \
            -DCMAKE_PREFIX_PATH="$install_prefix" \
            -DCMAKE_NO_SYSTEM_FROM_IMPORTED=ON \
            -DCMAKE_C_FLAGS="-I${install_prefix}/include" \
            -DBUILD_SHARED_LIBS=OFF \
            -DBUILD_CURL_EXE=OFF \
            -DBUILD_TESTING=OFF \
            -DBUILD_LIBCURL_DOCS=OFF \
            -DBUILD_MISC_DOCS=OFF \
            -DENABLE_CURL_MANUAL=OFF \
            -DCURL_USE_OPENSSL=ON \
            -DCURL_USE_SECTRANSP=OFF \
            -DOPENSSL_ROOT_DIR="$install_prefix" \
            -DOPENSSL_USE_STATIC_LIBS=ON \
            -DOPENSSL_INCLUDE_DIR="$install_prefix/include" \
            -DOPENSSL_SSL_LIBRARY="$install_prefix/lib/libssl.a" \
            -DOPENSSL_CRYPTO_LIBRARY="$install_prefix/lib/libcrypto.a" \
            -DCURL_ZLIB=ON \
            -DCURL_USE_LIBPSL=OFF \
            -DCURL_USE_LIBSSH2=OFF \
            -DCURL_BROTLI=OFF \
            -DCURL_ZSTD=OFF \
            -DUSE_APPLE_IDN=OFF \
            -DUSE_LIBIDN2=OFF \
            -DUSE_NGHTTP2=OFF \
            -DCURL_USE_GSSAPI=OFF \
            -DCURL_DISABLE_LDAP=ON \
            -DCURL_DISABLE_LDAPS=ON \
            -DCURL_DISABLE_FTP=ON \
            -DCURL_DISABLE_TFTP=ON \
            -DCURL_DISABLE_TELNET=ON \
            -DCURL_DISABLE_DICT=ON \
            -DCURL_DISABLE_FILE=ON \
            -DCURL_DISABLE_GOPHER=ON \
            -DCURL_DISABLE_IMAP=ON \
            -DCURL_DISABLE_POP3=ON \
            -DCURL_DISABLE_SMTP=ON \
            -DCURL_DISABLE_RTSP=ON \
            -DCURL_DISABLE_MQTT=ON \
            -DCURL_DISABLE_SMB=ON \
            -DCMAKE_INSTALL_PREFIX="$install_prefix"
        cmake --build "$curl_src/build" -j"$jobs"
        cmake --install "$curl_src/build"
        if nm -u "$install_prefix/lib/libcurl.a" 2>/dev/null | grep -q '_UI_OpenSSL'; then
            echo "ERROR: libcurl.a references _UI_OpenSSL (OpenSSL headers were shadowed)" >&2
            exit 1
        fi
        rm -rf "$curl_src"
    fi
    if [[ ! -f $install_prefix/lib/libdatachannel.a ]]; then
        echo "== Building libdatachannel (macOS $arch, target=$deploy_target)"
        CMAKE_PREFIX_PATH="${cmake_prefix_env}" \
        OPENSSL_ROOT_DIR="${install_prefix}" \
        XC_OPENSSL_STATIC=1 \
        XC_CMAKE_OSX_ARCHITECTURES="$arch" \
        MACOSX_DEPLOYMENT_TARGET="$deploy_target" \
            ci/scripts/build-deps.sh host
        rm -rf "$tp/libdatachannel/build-host"
    fi
    if [[ ! -f $install_prefix/lib/libopus.a ]]; then
        echo "== Building libopus (macOS $arch, target=$deploy_target, static)"
        rm -rf "$tp/opus/build-macos"
        cmake -S "$tp/opus" -B "$tp/opus/build-macos" -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_OSX_ARCHITECTURES="$arch" \
            -DCMAKE_OSX_DEPLOYMENT_TARGET="$deploy_target" \
            -DBUILD_SHARED_LIBS=OFF \
            -DOPUS_BUILD_TESTING=OFF \
            -DOPUS_BUILD_PROGRAMS=OFF \
            -DCMAKE_INSTALL_PREFIX="$install_prefix"
        cmake --build "$tp/opus/build-macos" -j"$jobs"
        cmake --install "$tp/opus/build-macos"
        rm -rf "$tp/opus/build-macos"
    fi
    if [[ ! -f $install_prefix/lib/libSDL2-2.0.0.dylib ]]; then
        echo "== Fetching & building SDL2 2.30.12 (macOS $arch, target=$deploy_target)"
        local sdl_src="$tp/sdl2-macos-src"
        rm -rf "$sdl_src"
        fetch_verified_tarball "$SDL2_URL" "$SDL2_SHA256" "$sdl_src" xzf
        cmake -S "$sdl_src" -B "$sdl_src/build" -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_OSX_ARCHITECTURES="$arch" \
            -DCMAKE_OSX_DEPLOYMENT_TARGET="$deploy_target" \
            -DSDL_SHARED=ON \
            -DSDL_STATIC=OFF \
            -DSDL_TEST=OFF \
            -DSDL_TESTS=OFF \
            -DCMAKE_INSTALL_PREFIX="$install_prefix"
        cmake --build "$sdl_src/build" -j"$jobs"
        cmake --install "$sdl_src/build"
        rm -rf "$sdl_src"
    fi
    if [[ ! -f $install_prefix/lib/libavcodec.dylib || ! -f $install_prefix/lib/libswscale.dylib ]]; then
        echo "== Fetching & building minimal H.264/VideoToolbox FFmpeg 7.1.1 (macOS $arch, target=$deploy_target)"
        local ff_src="$tp/ffmpeg-macos-src"
        rm -rf "$ff_src"
        fetch_verified_tarball "$FFMPEG_URL" "$FFMPEG_SHA256" "$ff_src" xJf
        local ff_extra_args=()
        if [[ $arch == x86_64 ]]; then
            ff_extra_args+=(--disable-x86asm)
        fi
        (
            cd "$ff_src"
            ASFLAGS="-arch ${arch} -mmacosx-version-min=${deploy_target}" \
            ./configure \
                --prefix="$install_prefix" \
                --cc=clang \
                --enable-shared \
                --disable-static \
                --disable-all \
                --disable-programs \
                --disable-doc \
                --disable-autodetect \
                --enable-pthreads \
                --enable-avcodec \
                --enable-avutil \
                --enable-swscale \
                --enable-decoder=h264,hevc \
                --enable-hwaccel=h264_videotoolbox \
                --enable-videotoolbox \
                --extra-cflags="-arch ${arch} -mmacosx-version-min=${deploy_target}" \
                --extra-objcflags="-arch ${arch} -mmacosx-version-min=${deploy_target}" \
                --extra-ldflags="-arch ${arch} -mmacosx-version-min=${deploy_target}" \
                ${ff_extra_args[@]+"${ff_extra_args[@]}"}
            if ! grep -q 'CONFIG_H264_VIDEOTOOLBOX_HWACCEL 1' config_components.h 2>/dev/null; then
                echo "ERROR: FFmpeg configure did not enable h264_videotoolbox hwaccel" >&2
                exit 1
            fi
            make -j"$jobs"
            make install
        )
        rm -rf "$ff_src"
    fi
    if [[ ! -f $install_prefix/share/fonts/DejaVuSans.ttf ]]; then
        echo "== Fetching DejaVuSans fonts (2.37)"
        local dj_src="$tp/dejavu-macos-src"
        rm -rf "$dj_src"
        mkdir -p "$install_prefix/share/fonts"
        fetch_verified_tarball "$DEJAVU_URL" "$DEJAVU_SHA256" "$dj_src" xjf
        cp "$dj_src/ttf/DejaVuSans.ttf" "$install_prefix/share/fonts/DejaVuSans.ttf"
        if [[ -f "$dj_src/ttf/DejaVuSans-Bold.ttf" ]]; then
            cp "$dj_src/ttf/DejaVuSans-Bold.ttf" "$install_prefix/share/fonts/DejaVuSans-Bold.ttf"
        fi
        rm -rf "$dj_src"
    fi
}

if [[ $deps_only == 1 ]]; then
    build_macos_deps
    echo "== macOS $arch dependencies ready in $install_prefix (target=$deploy_target)"
    exit 0
fi

build_macos_deps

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

echo "== Configuring macOS desktop build ($build, arch=$arch, target=$deploy_target, version=$version)"
cmake -S . -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$deploy_target" \
    -DCMAKE_PREFIX_PATH="$cmake_prefix_cli" \
    -DOPENSSL_ROOT_DIR="$install_prefix" \
    -DOPENSSL_USE_STATIC_LIBS=ON \
    -DOPENSSL_INCLUDE_DIR="$install_prefix/include" \
    -DOPENSSL_SSL_LIBRARY="$install_prefix/lib/libssl.a" \
    -DOPENSSL_CRYPTO_LIBRARY="$install_prefix/lib/libcrypto.a" \
    -DCURL_DIR="$install_prefix/lib/cmake/CURL" \
    -DXC_TARGET_PLATFORM=desktop \
    -DXC_APP_VERSION="$version" \
    -DXC_PREVIEW_BUILD="$preview_flag" \
    -DXC_WERROR=ON \
    ${ccache_cmake_args[@]+"${ccache_cmake_args[@]}"}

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
    "$install_prefix/share/fonts/DejaVuSans.ttf" \
    "$HOME/Library/Fonts/DejaVuSans.ttf" \
    /Library/Fonts/DejaVuSans.ttf \
    "${brew_prefix:+$brew_prefix/share/fonts/DejaVuSans.ttf}" \
    /usr/share/fonts/TTF/DejaVuSans.ttf || true)
font_bold=$(find_first_file \
    "$install_prefix/share/fonts/DejaVuSans-Bold.ttf" \
    "$HOME/Library/Fonts/DejaVuSans-Bold.ttf" \
    /Library/Fonts/DejaVuSans-Bold.ttf \
    "${brew_prefix:+$brew_prefix/share/fonts/DejaVuSans-Bold.ttf}" \
    /usr/share/fonts/TTF/DejaVuSans-Bold.ttf || true)
ca_bundle=$(find_first_file \
    /etc/ssl/cert.pem \
    "${brew_prefix:+$brew_prefix/etc/ca-certificates/cert.pem}" \
    "${brew_prefix:+$brew_prefix/etc/openssl@3/cert.pem}" || true)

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

extract_macho_minos() {
    local target="$1"
    otool -l "$target" | awk '
        /cmd LC_BUILD_VERSION/ { mode = "build"; next }
        /cmd LC_VERSION_MIN_MACOSX/ { mode = "min"; next }
        /cmd LC_/ { mode = ""; next }
        mode == "build" && $1 == "minos" { print $2; exit }
        mode == "min" && $1 == "version" { print $2; exit }
    '
}

version_le() {
    local actual="$1"
    local limit="$2"
    awk -v a="$actual" -v b="$limit" 'BEGIN {
        na = split(a, pa, ".")
        nb = split(b, pb, ".")
        n = (na > nb) ? na : nb
        for (i = 1; i <= n; i++) {
            va = (i <= na) ? int(pa[i]) : 0
            vb = (i <= nb) ? int(pb[i]) : 0
            if (va < vb) exit 0
            if (va > vb) exit 1
        }
        exit 0
    }'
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

        for dir in "$orig_dir" "$install_prefix/lib"; do
            if [[ -n $dir && -f "$dir/$rel" ]]; then
                printf '%s\n' "$dir/$rel"
                return 0
            fi
        done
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

# Fail-closed post-bundle verification:
#  1. Zero Homebrew, /usr/local, /usr/lib/libcurl*, or external/bundled libssl*/libcrypto* refs
#  2. Every Mach-O binary & dylib has minos <= $deploy_target
#  3. Info.plist LSMinimumSystemVersion matches $deploy_target
echo "== Verifying bundled Mach-O dependency closure and minos <= $deploy_target"
plist_min_ver=$(awk '
    /<key>LSMinimumSystemVersion<\/key>/ { want = 1; next }
    want && /<string>/ {
        sub(/.*<string>/, "", $0)
        sub(/<\/string>.*/, "", $0)
        print $0
        exit
    }
' "$app_bundle/Contents/Info.plist")
if [[ "$plist_min_ver" != "$deploy_target" ]]; then
    echo "ERROR: Info.plist LSMinimumSystemVersion ($plist_min_ver) does not match $deploy_target" >&2
    exit 1
fi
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
            /usr/lib/libcurl*|*/libcurl*.dylib|*/libssl*.dylib|*/libcrypto*.dylib|/opt/homebrew/*|/usr/local/*)
                echo "ERROR: forbidden dynamic dependency in $m: $dep (OpenSSL and curl must be statically linked)" >&2
                exit 1
                ;;
            /System/Library/*|/usr/lib/*|@executable_path/../Frameworks/*) ;;
            *)
                echo "ERROR: unrewritten or external dependency in $m: $dep" >&2
                exit 1
                ;;
        esac
    done < <(otool -L "$m" | tail -n +2 | awk '{print $1}')

    macho_minos=$(extract_macho_minos "$m")
    if [[ -z $macho_minos ]]; then
        echo "ERROR: missing LC_BUILD_VERSION / LC_VERSION_MIN_MACOSX in $m" >&2
        exit 1
    fi
    if ! version_le "$macho_minos" "$deploy_target"; then
        echo "ERROR: Mach-O minos $macho_minos in $m exceeds deployment target $deploy_target" >&2
        exit 1
    fi
done
if ((bundled_count == 0)); then
    echo "ERROR: no runtime dylibs were bundled into $frameworks_dir" >&2
    exit 1
fi
echo "== Verified $bundled_count bundled dylib(s) in $frameworks_dir (all minos <= $deploy_target)"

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
