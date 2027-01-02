#!/bin/bash
# Build native OpenXCloud for Linux Desktop & Steam Deck (x86_64) and package portable
# dist/OpenXCloud_<version>_linux_x86_64.tar.gz + dist/OpenXCloud_<version>_linux_x86_64.AppImage.
# Usage: release/scripts/build-desktop-linux.sh [--preview] [version]
set -euo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
cd "$here"

usage() {
    cat <<'EOF'
Usage: release/scripts/build-desktop-linux.sh [--preview] [--no-appimage] [version]

  version        App version string (default: repository VERSION).
  --preview      Compile with XC_PREVIEW_BUILD=1 (placeholder identity and watermark).
  --no-appimage  Skip .AppImage generation (build portable .tar.gz only).
  -h, --help     Show this help.

Environment overrides:
  BUILD_DIR            CMake build directory (default: build/desktop-release)
  CXX                  C++ compiler (default: clang++ if available, else g++)
  XC_APPIMAGETOOL      Path to appimagetool binary (auto-detected on PATH if unset)
  XC_REQUIRE_APPIMAGE  Set to 1 to fail if appimagetool is unavailable (used in CI)
  XC_USE_CCACHE        Set to 1 or 0 to control ccache launcher
EOF
}

preview=${PREVIEW_BUILD:-0}
skip_appimage=0
version=""
for arg in "$@"; do
    case "$arg" in
        --preview) preview=1 ;;
        --no-appimage) skip_appimage=1 ;;
        -h|--help) usage; exit 0 ;;
        --*) echo "Unknown option: $arg" >&2; usage >&2; exit 2 ;;
        *)
            if [[ -z $arg ]]; then
                echo "Invalid empty version argument" >&2
                exit 2
            fi
            if [[ -n $version ]]; then
                echo "Unexpected extra argument: $arg" >&2
                exit 2
            fi
            version=$arg
            ;;
    esac
done

repo_version=$(cat "$here/VERSION" 2>/dev/null || echo 0.0.0-dev)
version=${version:-$repo_version}

if [[ -z ${CXX:-} ]]; then
    if command -v clang++ >/dev/null 2>&1; then
        CXX=clang++
    else
        CXX=g++
    fi
fi
case "$CXX" in
    *clang++*) CC_FOR_CXX=${CXX//clang++/clang} ;;
    *g++*)     CC_FOR_CXX=${CXX//g++/gcc} ;;
    *)         CC_FOR_CXX=${CC:-cc} ;;
esac

tp=third_party
build=${BUILD_DIR:-build/desktop-release}

if [[ ! -d $tp/libdatachannel || ! -d $tp/qrcodegen || ! -d $tp/stb ]]; then
    echo "== Fetching third-party dependencies"
    ci/scripts/fetch-deps.sh
fi
if [[ ! -f $tp/install-host/lib/libdatachannel.a ]]; then
    echo "== Building host third-party dependencies"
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

echo "== Configuring desktop build ($build, CXX=$CXX, version=$version)"
cmake -S . -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -march=x86-64 -DNDEBUG" \
    -DCMAKE_CXX_FLAGS_RELEASE="-O2 -march=x86-64 -DNDEBUG" \
    -DCMAKE_C_COMPILER="$CC_FOR_CXX" \
    -DCMAKE_CXX_COMPILER="$CXX" \
    -DXC_TARGET_PLATFORM=desktop \
    -DXC_APP_VERSION="$version" \
    -DXC_PREVIEW_BUILD="$preview_flag" \
    -DXC_WERROR=ON \
    "${ccache_cmake_args[@]}"

jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
echo "== Building openxcloud-desktop"
cmake --build "$build" --target openxcloud-desktop -j"$jobs"

bin="$build/platforms/desktop/openxcloud-desktop"
if [[ ! -x $bin ]]; then
    echo "Expected built binary at $bin" >&2
    exit 1
fi

# Standard AppImage system/GPU/display/audio excludelist: these libraries must come from the
# target host OS (SteamOS, Arch, Ubuntu, Fedora) to preserve glibc, Mesa/VAAPI, Wayland/X11,
# and PipeWire/PulseAudio/ALSA compatibility.
APPIMAGE_EXCLUDELIST=(
    "ld-linux*.so*"
    "libc.so*"
    "libm.so*"
    "libmvec.so*"
    "libpthread.so*"
    "libdl.so*"
    "librt.so*"
    "libresolv.so*"
    "libnss_*.so*"
    "libnsl.so*"
    "libutil.so*"
    "libanl.so*"
    "libgcc_s.so*"
    "libstdc++.so*"
    "libGL.so*"
    "libGLX.so*"
    "libEGL.so*"
    "libGLdispatch.so*"
    "libOpenGL.so*"
    "libGLESv2.so*"
    "libvulkan.so*"
    "libdrm.so*"
    "libgbm.so*"
    "libva.so*"
    "libva-*.so*"
    "libvdpau.so*"
    "libX11.so*"
    "libX11-xcb.so*"
    "libXext.so*"
    "libXfixes.so*"
    "libXrandr.so*"
    "libXi.so*"
    "libXcursor.so*"
    "libXinerama.so*"
    "libXss.so*"
    "libXxf86vm.so*"
    "libxcb*.so*"
    "libwayland-*.so*"
    "libxkbcommon*.so*"
    "libasound.so*"
    "libpulse*.so*"
    "libpipewire*.so*"
    "libjack*.so*"
    "libdbus-1.so*"
    "libsystemd.so*"
    "libudev.so*"
    "libfontconfig.so*"
    "libfreetype.so*"
    "libharfbuzz.so*"
    "libz.so*"
    "libexpat.so*"
    "libgpg-error.so*"
    "libgcrypt.so*"
    "libcom_err.so*"
    "libkeyutils.so*"
    "libp11-kit.so*"
    "libthai.so*"
    "libfribidi.so*"
    "libgmp.so*"
    "libuuid.so*"
    "libblkid.so*"
    "libmount.so*"
    "libselinux.so*"
    "libcap.so*"
    "libffi.so*"
    "libpcre2-8.so*"
    "libglib-2.0.so*"
    "libgobject-2.0.so*"
    "libgio-2.0.so*"
    "libgmodule-2.0.so*"
    "libXau.so*"
    "libXdmcp.so*"
    "libXrender.so*"
    "libglapi.so*"
    "libzstd.so*"
    "liblzma.so*"
)

is_excluded_lib() {
    local base="$1"
    local pat
    for pat in "${APPIMAGE_EXCLUDELIST[@]}"; do
        # shellcheck disable=SC2053
        if [[ "$base" == $pat ]]; then
            return 0
        fi
    done
    return 1
}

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
    /usr/share/fonts/TTF/DejaVuSans.ttf \
    /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf \
    /usr/share/fonts/dejavu/DejaVuSans.ttf \
    /usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf || true)
font_bold=$(find_first_file \
    /usr/share/fonts/TTF/DejaVuSans-Bold.ttf \
    /usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf \
    /usr/share/fonts/dejavu/DejaVuSans-Bold.ttf \
    /usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf || true)
ca_bundle=$(find_first_file \
    /etc/ssl/certs/ca-certificates.crt \
    /etc/pki/tls/certs/ca-bundle.crt \
    /etc/ssl/cert.pem || true)

if [[ -z $font_regular ]]; then
    echo "Missing DejaVuSans.ttf font on build host (install fonts-dejavu-core or ttf-dejavu)" >&2
    exit 1
fi
if [[ -z $ca_bundle ]]; then
    echo "Missing system CA bundle (ca-certificates.crt)" >&2
    exit 1
fi

appdir="$build/AppDir"
rm -rf "$appdir"
mkdir -p \
    "$appdir/usr/bin" \
    "$appdir/usr/lib" \
    "$appdir/usr/share/openxcloud/fonts" \
    "$appdir/usr/share/applications" \
    "$appdir/usr/share/icons/hicolor/512x512/apps"

cp "$bin" "$appdir/usr/bin/openxcloud-desktop"
chmod 755 "$appdir/usr/bin/openxcloud-desktop"
if command -v strip >/dev/null 2>&1; then
    strip --strip-unneeded "$appdir/usr/bin/openxcloud-desktop" || true
fi

cp "$here/brand/openxcloud-logo.png" "$appdir/usr/share/openxcloud/logo.png"
cp "$here/brand/openxcloud-app-icon-512.png" "$appdir/usr/share/openxcloud/icon.png"
cp "$ca_bundle" "$appdir/usr/share/openxcloud/ca-certificates.crt"
cp "$font_regular" "$appdir/usr/share/openxcloud/fonts/DejaVuSans.ttf"
if [[ -n $font_bold ]]; then
    cp "$font_bold" "$appdir/usr/share/openxcloud/fonts/DejaVuSans-Bold.ttf"
fi

desktop_file="$here/platforms/desktop/app/io.github.batjeciftci.openxcloud.desktop"
icon_file="$here/brand/openxcloud-app-icon-512.png"
# Rewrite Exec=openxcloud-desktop -> Exec=AppRun inside AppDir so AppImage desktop
# integration launches through AppRun (with bundled libraries) instead of a missing host PATH binary.
sed 's/^Exec=openxcloud-desktop$/Exec=AppRun/' "$desktop_file" > "$appdir/io.github.batjeciftci.openxcloud.desktop"
if ! grep -qx 'Exec=AppRun' "$appdir/io.github.batjeciftci.openxcloud.desktop"; then
    echo "ERROR: failed to rewrite Exec=AppRun in staged AppDir desktop entry" >&2
    exit 1
fi
cp "$appdir/io.github.batjeciftci.openxcloud.desktop" \
   "$appdir/usr/share/applications/io.github.batjeciftci.openxcloud.desktop"
cp "$icon_file" "$appdir/usr/share/icons/hicolor/512x512/apps/io.github.batjeciftci.openxcloud.png"
cp "$icon_file" "$appdir/io.github.batjeciftci.openxcloud.png"

cat > "$appdir/AppRun" <<'EOF'
#!/bin/sh
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
export XC_ORIG_LD_LIBRARY_PATH_SET="${LD_LIBRARY_PATH+1}"
export XC_ORIG_LD_LIBRARY_PATH="${LD_LIBRARY_PATH-}"
if [ -d "$HERE/usr/lib" ]; then
    export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
exec "$HERE/usr/bin/openxcloud-desktop" "$@"
EOF
chmod 755 "$appdir/AppRun"

echo "== Bundling non-system shared libraries into AppDir/usr/lib"
ldd_out=$(ldd "$appdir/usr/bin/openxcloud-desktop")
if printf '%s\n' "$ldd_out" | grep -q '=> not found'; then
    echo "ERROR: unresolved shared library dependencies in openxcloud-desktop:" >&2
    printf '%s\n' "$ldd_out" | grep '=> not found' >&2
    exit 1
fi
while IFS=$'\t' read -r needed_name lib_path; do
    [[ -n $needed_name && -n $lib_path && -f $lib_path ]] || continue
    soname=$(basename "$needed_name")
    target_base=$(basename "$lib_path")
    if is_excluded_lib "$soname" || is_excluded_lib "$target_base"; then
        continue
    fi
    if [[ ! -f "$appdir/usr/lib/$soname" ]]; then
        cp -Lf "$lib_path" "$appdir/usr/lib/$soname.tmp"
        chmod 644 "$appdir/usr/lib/$soname.tmp"
        mv -f "$appdir/usr/lib/$soname.tmp" "$appdir/usr/lib/$soname"
    fi
done < <(printf '%s\n' "$ldd_out" | awk '/=> \// { print $1 "\t" $3 }')

echo "== Validating bundled shared libraries in AppDir/usr/lib"
bundled_lib_count=0
shopt -s nullglob
for staged_lib in "$appdir/usr/lib/"*; do
    bundled_lib_count=$((bundled_lib_count + 1))
    if [[ -L "$staged_lib" || ! -f "$staged_lib" || ! -s "$staged_lib" ]]; then
        echo "ERROR: bundled library is missing, symlinked, or empty: $staged_lib" >&2
        exit 1
    fi
    elf_magic=$(od -An -tx1 -N4 "$staged_lib" | tr -d ' \t\r\n')
    if [[ "$elf_magic" != "7f454c46" ]]; then
        echo "ERROR: bundled library lacks ELF magic (got '$elf_magic'): $staged_lib" >&2
        exit 1
    fi
done
shopt -u nullglob
if [[ $bundled_lib_count -eq 0 ]]; then
    echo "ERROR: zero bundled shared libraries found in $appdir/usr/lib" >&2
    exit 1
fi
echo "== Verified $bundled_lib_count bundled ELF shared libraries"

mkdir -p "$here/dist"
tar_name="OpenXCloud_${version}_linux_x86_64"
tar_stage="$build/tar-stage"
rm -rf "$tar_stage"
mkdir -p "$tar_stage"
cp -a "$appdir" "$tar_stage/$tar_name"
tarball="$here/dist/${tar_name}.tar.gz"
tar -C "$tar_stage" -czf "$tarball" "$tar_name"
echo "== Built portable tarball: $tarball"
sha256sum "$tarball"

appimagetool="${XC_APPIMAGETOOL:-}"
if [[ -z $appimagetool ]]; then
    appimagetool=$(command -v appimagetool || true)
fi

appimage="$here/dist/${tar_name}.AppImage"
if [[ $skip_appimage == 1 ]]; then
    echo "== --no-appimage set; skipped .AppImage generation (tarball ready at $tarball)"
elif [[ -n $appimagetool && -x $appimagetool ]]; then
    echo "== Building AppImage with $appimagetool"
    ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$appimagetool" --no-appstream "$appdir" "$appimage"
    chmod 755 "$appimage"
    echo "== Built AppImage: $appimage"
    sha256sum "$appimage"
else
    if [[ ${XC_REQUIRE_APPIMAGE:-0} == 1 ]]; then
        echo "ERROR: XC_REQUIRE_APPIMAGE=1 but appimagetool was not found" >&2
        exit 1
    fi
    echo "== appimagetool not found; skipped .AppImage generation (tarball ready at $tarball)"
fi
