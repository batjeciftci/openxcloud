#!/bin/bash
# Build third-party libraries (after tools/fetch-deps.sh):
#   third_party/install-host   libdatachannel for the desktop test client
#   third_party/install-webos  libdatachannel + libopus (static) for the TV
# Desktop also needs: libssl-dev libcurl4-openssl-dev libopus-dev (apt).
# Usage: tools/build-deps.sh [all|webos|host]   (default: all; CI uses webos)
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo/third_party"
tp=$(pwd)
tc_root=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}
# Prefer the repo's corrected toolchain file (explicit --sysroot; the Buildroot wrapper is broken on
# macOS arm64). GCC 12 targeting ARM hangs in plihandler.cpp with -O3, so use -O2.
if [[ -f "$repo/cmake/webos-toolchain.cmake" ]]; then
    toolchain="$repo/cmake/webos-toolchain.cmake"
else
    toolchain="$tc_root/share/buildroot/toolchainfile.cmake"
fi

ldc_flags=(-DBUILD_SHARED_LIBS=OFF -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG"
    -DWEBOS_TOOLCHAIN="$tc_root")

only=${1:-all}

if [[ $only != webos ]]; then
echo "== libdatachannel (host)"
cmake -S libdatachannel -B libdatachannel/build-host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    "${ldc_flags[@]}" -DCMAKE_INSTALL_PREFIX="$tp/install-host" >/dev/null
cmake --build libdatachannel/build-host >/dev/null
cmake --install libdatachannel/build-host >/dev/null
fi

if [[ $only != host ]]; then
sysroot="$tc_root/arm-webos-linux-gnueabi/sysroot"
export PKG_CONFIG_SYSROOT_DIR="$sysroot"
export PKG_CONFIG_LIBDIR="$sysroot/usr/lib/pkgconfig:$sysroot/usr/share/pkgconfig"
export PKG_CONFIG_PATH=""

echo "== libdatachannel (webOS; shared OpenSSL so curl and WebRTC share one copy)"
cmake -S libdatachannel -B libdatachannel/build-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DCMAKE_BUILD_TYPE=Release "${ldc_flags[@]}" -DCMAKE_INSTALL_PREFIX="$tp/install-webos"
cmake --build libdatachannel/build-webos >/dev/null
cmake --install libdatachannel/build-webos >/dev/null

echo "== libopus (webOS, static)"
cmake -S opus -B opus/build-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DWEBOS_TOOLCHAIN="$tc_root" \
    -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$tp/install-webos"
cmake --build opus/build-webos >/dev/null
cmake --install opus/build-webos >/dev/null
mkdir -p "$tp/install-webos"
printf '%s\n' "-O2 -DNDEBUG" > "$tp/install-webos/.xc-deps-flags"
fi

echo "Done."
