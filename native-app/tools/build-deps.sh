#!/bin/bash
# Build third-party libraries (after tools/fetch-deps.sh):
#   third_party/install-host   libdatachannel for the desktop test client
#   third_party/install-webos  libdatachannel + libopus (static) for the TV
# Desktop also needs: libssl-dev libcurl4-openssl-dev libopus-dev (apt).
# Usage: tools/build-deps.sh [all|webos|host|tizen]   (default: all; CI uses webos)
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo/third_party"
tp=$(pwd)
tc_root=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}
# Prefer the repo's corrected toolchain file (explicit --sysroot; the Buildroot wrapper is broken on
# macOS arm64). GCC 12 targeting ARM hangs in plihandler.cpp with -O3, so use -O2.
if [[ -f "$repo/webos/toolchain.cmake" ]]; then
    toolchain="$repo/webos/toolchain.cmake"
else
    toolchain="$tc_root/share/buildroot/toolchainfile.cmake"
fi

ldc_flags=(-DBUILD_SHARED_LIBS=OFF -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG"
    -DWEBOS_TOOLCHAIN="$tc_root")

only=${1:-all}

if [[ $only != webos && $only != tizen ]]; then
echo "== libdatachannel (host)"
cmake -S libdatachannel -B libdatachannel/build-host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    "${ldc_flags[@]}" -DCMAKE_INSTALL_PREFIX="$tp/install-host" >/dev/null
cmake --build libdatachannel/build-host >/dev/null
cmake --install libdatachannel/build-host >/dev/null
fi

if [[ $only != host && $only != tizen ]]; then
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

if [[ $only == tizen ]]; then
emsdk=${EMSDK:-/opt/emsdk}
export EM_CONFIG=${EM_CONFIG:-$emsdk/.emscripten}
em_cache=${EM_CACHE:-$emsdk/em_cache}

ssl_bc=$(find "$em_cache" -name 'libssl-mt.bc' -print -quit 2>/dev/null || true)
crypto_bc=$(find "$em_cache" -name 'libcrypto-mt.bc' -print -quit 2>/dev/null || true)
if [[ -z $ssl_bc || -z $crypto_bc ]]; then
    echo "Emscripten Tizen port cache missing (libssl-mt.bc/libcrypto-mt.bc); run inside xc-tizen-build" >&2
    exit 1
fi
port_root=$(dirname "$ssl_bc")

patch="$repo/tizen/patches/libdatachannel-emscripten-1.39.4.7.patch"
if git -C libdatachannel apply --reverse --check "$patch" >/dev/null 2>&1; then
    :
elif git -C libdatachannel apply --check "$patch" >/dev/null 2>&1; then
    git -C libdatachannel apply "$patch"
else
    echo "Tizen libdatachannel compatibility patch does not apply cleanly" >&2
    exit 1
fi

echo "== libdatachannel (tizen wasm)"
emcmake cmake -S libdatachannel -B libdatachannel/build-tizen -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-D_GNU_SOURCE -pthread -s USE_PTHREADS=1 -s USE_SSL=1 -s USE_CRYPTO=1" \
    -DCMAKE_CXX_FLAGS="-D_GNU_SOURCE -pthread -s USE_PTHREADS=1 -s USE_SSL=1 -s USE_CRYPTO=1" \
    -DCMAKE_C_FLAGS_RELEASE="-O1 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O1 -DNDEBUG" \
    -DBUILD_SHARED_LIBS=OFF -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON \
    -DOPENSSL_INCLUDE_DIR="$port_root/include" \
    -DOPENSSL_SSL_LIBRARY="$ssl_bc" -DOPENSSL_CRYPTO_LIBRARY="$crypto_bc" \
    -DCMAKE_INSTALL_PREFIX="$tp/install-tizen"
cmake --build libdatachannel/build-tizen -j"$(nproc)"
cmake --install libdatachannel/build-tizen

echo "== libopus (tizen wasm)"
emcmake cmake -S opus -B opus/build-tizen -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-D_GNU_SOURCE -pthread -s USE_PTHREADS=1" \
    -DCMAKE_CXX_FLAGS="-D_GNU_SOURCE -pthread -s USE_PTHREADS=1" \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$tp/install-tizen"
cmake --build opus/build-tizen -j"$(nproc)"
cmake --install opus/build-tizen
fi

echo "Done."
