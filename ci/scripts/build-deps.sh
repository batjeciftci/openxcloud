#!/bin/bash
# Build third-party libraries (after ci/scripts/fetch-deps.sh):
#   third_party/install-host   libdatachannel for the desktop test client
#   third_party/install-webos  libdatachannel + libopus (static) for the TV
# Desktop also needs: libssl-dev libcurl4-openssl-dev libopus-dev (apt).
# Usage: ci/scripts/build-deps.sh [all|webos|host|tizen|android] [android_abis]   (default: all; CI uses webos)
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo/third_party"
tp=$(pwd)
tc_root=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}
# Prefer the repo's corrected toolchain file (explicit --sysroot; the Buildroot wrapper is broken on
# macOS arm64). GCC 12 targeting ARM hangs in plihandler.cpp with -O3, so use -O2.
if [[ -f "$repo/platforms/webos/toolchain.cmake" ]]; then
    toolchain="$repo/platforms/webos/toolchain.cmake"
else
    toolchain="$tc_root/share/buildroot/toolchainfile.cmake"
fi

ldc_flags=(-DBUILD_SHARED_LIBS=OFF -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG"
    -DWEBOS_TOOLCHAIN="$tc_root")

sha256_stream() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$@"
    else
        shasum -a 256 "$@"
    fi
}

hash_patch_files() {
    sha256_stream -- "$@" | awk '{print $1}' | sha256_stream | cut -d' ' -f1
}

hash_patch_dir() {
    local dir=$1
    (cd "$dir" && sha256_stream -- *.patch | LC_ALL=C sort | sha256_stream | cut -d' ' -f1)
}

apply_dep_patch() {
    local dir=$1 patch=$2
    if git -C "$dir" apply --check --unidiff-zero "$patch" >/dev/null 2>&1; then
        git -C "$dir" apply --unidiff-zero "$patch"
        return 0
    fi
    echo "Compatibility patch $patch does not apply cleanly to $dir" >&2
    exit 1
}

apply_dep_patches() {
    local dir=$1
    shift
    local want_sha stamp
    want_sha=$(hash_patch_files "$@")
    stamp="$dir/.xc-applied-patches-sha"
    if [[ -f $stamp && "$(cat "$stamp" 2>/dev/null || true)" == "$want_sha" ]] &&
       ! git -C "$dir" diff --ignore-submodules=all --quiet -- 2>/dev/null; then
        return 0
    fi
    git -C "$dir" checkout -- . >/dev/null 2>&1 || true
    local patch
    for patch in "$@"; do
        apply_dep_patch "$dir" "$patch"
    done
    mkdir -p "$dir"
    printf '%s\n' "$want_sha" > "$stamp"
}

common_patches="$repo/ci/patches"
common_patches_sha=$(hash_patch_dir "$common_patches")
common_ldc_patch="$common_patches/libdatachannel-openxcloud-transport.patch"
common_juice_patch="$common_patches/libjuice-openxcloud-stun-rtt-buffers.patch"

only=${1:-all}

if [[ $only != tizen ]]; then
    apply_dep_patches libdatachannel "$common_ldc_patch"
    apply_dep_patches libdatachannel/deps/libjuice "$common_juice_patch"
fi

if [[ $only != webos && $only != tizen && $only != android ]]; then
echo "== libdatachannel (host)"
host_common_stamp="$tp/install-host/.xc-common-patches-sha"
if [[ ! -f "$tp/install-host/lib/libdatachannel.a" ||
      "$(cat "$host_common_stamp" 2>/dev/null || true)" != "$common_patches_sha" ]]; then
    rm -rf libdatachannel/build-host
fi
host_extra_flags=()
if [[ -n ${XC_CMAKE_OSX_ARCHITECTURES:-} ]]; then
    host_extra_flags+=(-DCMAKE_OSX_ARCHITECTURES="$XC_CMAKE_OSX_ARCHITECTURES")
fi
if [[ -n ${MACOSX_DEPLOYMENT_TARGET:-} ]]; then
    host_extra_flags+=(-DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET")
fi
if [[ ${XC_OPENSSL_STATIC:-0} == 1 && -n ${OPENSSL_ROOT_DIR:-} ]]; then
    host_extra_flags+=(
        -DCMAKE_NO_SYSTEM_FROM_IMPORTED=ON
        -DOPENSSL_ROOT_DIR="$OPENSSL_ROOT_DIR"
        -DOPENSSL_USE_STATIC_LIBS=ON
        -DOPENSSL_INCLUDE_DIR="$OPENSSL_ROOT_DIR/include"
        -DOPENSSL_SSL_LIBRARY="$OPENSSL_ROOT_DIR/lib/libssl.a"
        -DOPENSSL_CRYPTO_LIBRARY="$OPENSSL_ROOT_DIR/lib/libcrypto.a"
    )
fi
cmake -S libdatachannel -B libdatachannel/build-host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    "${ldc_flags[@]}" ${host_extra_flags[@]+"${host_extra_flags[@]}"} \
    -DCMAKE_INSTALL_PREFIX="$tp/install-host" >/dev/null
cmake --build libdatachannel/build-host >/dev/null
cmake --install libdatachannel/build-host >/dev/null
mkdir -p "$tp/install-host"
printf '%s\n' "$common_patches_sha" > "$host_common_stamp"
fi

if [[ $only != host && $only != tizen && $only != android ]]; then
sysroot="$tc_root/arm-webos-linux-gnueabi/sysroot"
export PKG_CONFIG_SYSROOT_DIR="$sysroot"
export PKG_CONFIG_LIBDIR="$sysroot/usr/lib/pkgconfig:$sysroot/usr/share/pkgconfig"
export PKG_CONFIG_PATH=""

echo "== libdatachannel (webOS; shared OpenSSL so curl and WebRTC share one copy)"
webos_common_stamp="$tp/install-webos/.xc-common-patches-sha"
if [[ ! -f "$tp/install-webos/lib/libdatachannel.a" ||
      "$(cat "$webos_common_stamp" 2>/dev/null || true)" != "$common_patches_sha" ]]; then
    rm -rf libdatachannel/build-webos
fi
cmake -S libdatachannel -B libdatachannel/build-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DCMAKE_BUILD_TYPE=Release "${ldc_flags[@]}" -DCMAKE_INSTALL_PREFIX="$tp/install-webos"
cmake --build libdatachannel/build-webos >/dev/null
cmake --install libdatachannel/build-webos >/dev/null

echo "== libopus (webOS, static)"
rm -rf opus/build-webos
cmake -S opus -B opus/build-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DWEBOS_TOOLCHAIN="$tc_root" \
    -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$tp/install-webos"
cmake --build opus/build-webos >/dev/null
cmake --install opus/build-webos >/dev/null
mkdir -p "$tp/install-webos"
printf '%s\n' "-O2 -DNDEBUG" > "$tp/install-webos/.xc-deps-flags"
printf '%s\n' "$common_patches_sha" > "$webos_common_stamp"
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

patches="$repo/platforms/tizen/patches"
apply_dep_patches libdatachannel "$common_ldc_patch" "$patches/libdatachannel-emscripten-1.39.4.7.patch"
apply_dep_patches libdatachannel/deps/libjuice "$common_juice_patch" "$patches/libjuice-emscripten-1.39.4.7.patch"
apply_dep_patches libdatachannel/deps/usrsctp "$patches/usrsctp-emscripten-1.39.4.7.patch"

tizen_common_stamp="$tp/install-tizen/.xc-common-patches-sha"
if [[ ! -f "$tp/install-tizen/lib/libdatachannel.a" ||
      "$(cat "$tizen_common_stamp" 2>/dev/null || true)" != "$common_patches_sha" ]]; then
    rm -rf libdatachannel/build-tizen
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
rm -rf opus/build-tizen
emcmake cmake -S opus -B opus/build-tizen -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-D_GNU_SOURCE -pthread -s USE_PTHREADS=1" \
    -DCMAKE_CXX_FLAGS="-D_GNU_SOURCE -pthread -s USE_PTHREADS=1" \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$tp/install-tizen"
cmake --build opus/build-tizen -j"$(nproc)"
cmake --install opus/build-tizen

mkdir -p "$tp/install-tizen"
hash_patch_dir "$patches" > "$tp/install-tizen/.xc-patches-sha"
printf '%s\n' "$common_patches_sha" > "$tizen_common_stamp"
fi

if [[ $only == android ]]; then
ndk=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}
if [[ -z $ndk || ! -f "$ndk/build/cmake/android.toolchain.cmake" ]]; then
    echo "ANDROID_NDK_HOME missing or invalid; run inside xc-android-build:latest" >&2
    exit 1
fi
android_toolchain="$ndk/build/cmake/android.toolchain.cmake"
android_abis_str=${2:-${XC_ANDROID_ABIS:-"armeabi-v7a arm64-v8a x86_64"}}
android_abis_str=${android_abis_str//,/ }
read -r -a android_abis <<< "$android_abis_str"
jobs=$(nproc 2>/dev/null || echo 4)

openssl_version=$(sed -n 's#.*openssl-\([0-9][0-9.]*\)\.tar\.gz.*#\1#p' "$repo/ci/scripts/fetch-deps.sh" | head -n1)
if [[ -z $openssl_version && -f "$tp/openssl/VERSION.dat" ]]; then
    ssl_major=$(sed -n 's/^MAJOR=//p' "$tp/openssl/VERSION.dat" | head -n1)
    ssl_minor=$(sed -n 's/^MINOR=//p' "$tp/openssl/VERSION.dat" | head -n1)
    ssl_patch=$(sed -n 's/^PATCH=//p' "$tp/openssl/VERSION.dat" | head -n1)
    if [[ -n $ssl_major && -n $ssl_minor && -n $ssl_patch ]]; then
        openssl_version="$ssl_major.$ssl_minor.$ssl_patch"
    fi
fi
openssl_version=${openssl_version:-unknown}

for abi in "${android_abis[@]}"; do
    case "$abi" in
        armeabi-v7a) ssl_target=android-arm ;;
        arm64-v8a)   ssl_target=android-arm64 ;;
        x86_64)      ssl_target=android-x86_64 ;;
        *)
            echo "Unsupported Android ABI: $abi (expected armeabi-v7a, arm64-v8a, x86_64)" >&2
            exit 1
            ;;
    esac
    prefix="$tp/install-android/$abi"
    mkdir -p "$prefix"

    android_cmake_common=(
        -G Ninja
        -DCMAKE_TOOLCHAIN_FILE="$android_toolchain"
        -DANDROID_ABI="$abi"
        -DANDROID_PLATFORM=android-21
        -DANDROID_STL=c++_shared
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG -ffunction-sections -fdata-sections"
        -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG -ffunction-sections -fdata-sections"
        -DCMAKE_INSTALL_PREFIX="$prefix"
    )

    ssl_stamp="$prefix/.xc-openssl-version"
    ssl_stale=0
    if [[ ! -f "$prefix/lib/libssl.a" || ! -f "$prefix/lib/libcrypto.a" ]]; then
        ssl_stale=1
    elif [[ ! -f $ssl_stamp ]] || [[ $(cat "$ssl_stamp") != "$openssl_version" ]]; then
        ssl_stale=1
    fi
    if (( ssl_stale )); then
        rm -f "$prefix/lib/libssl.a" "$prefix/lib/libcrypto.a" "$prefix/lib/libcurl.a" \
            "$prefix/lib/libdatachannel.a"
        echo "== OpenSSL $openssl_version (android/$abi)"
        ssl_build="$tp/openssl/build-android-$abi"
        rm -rf "$ssl_build"
        mkdir -p "$ssl_build"
        (
            cd "$ssl_build"
            export ANDROID_NDK_ROOT="$ndk"
            export PATH="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
            "$tp/openssl/Configure" "$ssl_target" -D__ANDROID_API__=21 \
                -ffunction-sections -fdata-sections \
                no-shared no-tests no-ui-console no-docs no-legacy no-quic \
                no-cms no-ts no-ocsp no-srp no-gost no-sm2 no-sm3 no-sm4 \
                no-aria no-bf no-camellia no-cast no-idea no-md2 no-md4 \
                no-mdc2 no-rc2 no-rc4 no-rc5 no-rmd160 no-seed no-whirlpool \
                no-comp \
                --prefix="$prefix" --libdir=lib >/dev/null
            make -j"$jobs" build_libs >/dev/null
            make install_dev >/dev/null
        )
        printf '%s\n' "$openssl_version" > "$ssl_stamp"
    fi

    if [[ ! -f "$prefix/lib/libcurl.a" ]]; then
        echo "== curl 8.12.1 (android/$abi)"
        rm -rf "$tp/curl/build-android-$abi"
        cmake -S "$tp/curl" -B "$tp/curl/build-android-$abi" "${android_cmake_common[@]}" \
            -DBUILD_SHARED_LIBS=OFF \
            -DBUILD_CURL_EXE=OFF \
            -DBUILD_TESTING=OFF \
            -DBUILD_LIBCURL_DOCS=OFF \
            -DBUILD_MISC_DOCS=OFF \
            -DENABLE_CURL_MANUAL=OFF \
            -DCURL_USE_OPENSSL=ON \
            -DOPENSSL_ROOT_DIR="$prefix" \
            -DOPENSSL_INCLUDE_DIR="$prefix/include" \
            -DOPENSSL_SSL_LIBRARY="$prefix/lib/libssl.a" \
            -DOPENSSL_CRYPTO_LIBRARY="$prefix/lib/libcrypto.a" \
            -DCURL_ZLIB=ON \
            -DCURL_USE_LIBPSL=OFF \
            -DCURL_USE_LIBSSH2=OFF \
            -DCURL_BROTLI=OFF \
            -DCURL_ZSTD=OFF \
            -DUSE_LIBIDN2=OFF \
            -DUSE_NGHTTP2=OFF \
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
            -DCMAKE_FIND_ROOT_PATH="$prefix" \
            -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=BOTH \
            -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=BOTH \
            -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=BOTH >/dev/null
        cmake --build "$tp/curl/build-android-$abi" -j"$jobs" >/dev/null
        cmake --install "$tp/curl/build-android-$abi" >/dev/null
    fi

    if [[ ! -f "$prefix/lib/libSDL2.so" ]]; then
        echo "== SDL2 2.30.12 (android/$abi)"
        rm -rf "$tp/sdl2/build-android-$abi"
        cmake -S "$tp/sdl2" -B "$tp/sdl2/build-android-$abi" "${android_cmake_common[@]}" \
            -DSDL_SHARED=ON \
            -DSDL_STATIC=OFF \
            -DSDL_TEST=OFF \
            -DSDL_HIDAPI=ON \
            -DSDL_OPENGLES=ON \
            -DSDL_VULKAN=OFF >/dev/null
        cmake --build "$tp/sdl2/build-android-$abi" -j"$jobs" >/dev/null
        cmake --install "$tp/sdl2/build-android-$abi" >/dev/null
    fi

    common_stamp="$prefix/.xc-common-patches-sha"
    ldc_stale=0
    if [[ ! -f "$prefix/lib/libdatachannel.a" ]]; then
        ldc_stale=1
    elif [[ "$(cat "$common_stamp" 2>/dev/null || true)" != "$common_patches_sha" ]]; then
        ldc_stale=1
    fi
    if (( ldc_stale )); then
        rm -f "$prefix/lib/libdatachannel.a" "$prefix/lib/libjuice.a"
        echo "== libdatachannel (android/$abi)"
        rm -rf "$tp/libdatachannel/build-android-$abi"
        cmake -S "$tp/libdatachannel" -B "$tp/libdatachannel/build-android-$abi" "${android_cmake_common[@]}" \
            -DBUILD_SHARED_LIBS=OFF \
            -DNO_WEBSOCKET=ON \
            -DNO_EXAMPLES=ON \
            -DNO_TESTS=ON \
            -DOPENSSL_ROOT_DIR="$prefix" \
            -DOPENSSL_INCLUDE_DIR="$prefix/include" \
            -DOPENSSL_SSL_LIBRARY="$prefix/lib/libssl.a" \
            -DOPENSSL_CRYPTO_LIBRARY="$prefix/lib/libcrypto.a" \
            -DCMAKE_FIND_ROOT_PATH="$prefix" \
            -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=BOTH \
            -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=BOTH \
            -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=BOTH >/dev/null
        cmake --build "$tp/libdatachannel/build-android-$abi" -j"$jobs" >/dev/null
        cmake --install "$tp/libdatachannel/build-android-$abi" >/dev/null
        printf '%s\n' "$common_patches_sha" > "$common_stamp"
    fi

    if [[ ! -f "$prefix/lib/libopus.a" ]]; then
        echo "== libopus (android/$abi)"
        rm -rf "$tp/opus/build-android-$abi"
        cmake -S "$tp/opus" -B "$tp/opus/build-android-$abi" "${android_cmake_common[@]}" \
            -DBUILD_SHARED_LIBS=OFF \
            -DOPUS_BUILD_TESTING=OFF \
            -DOPUS_BUILD_PROGRAMS=OFF \
            -DCMAKE_POSITION_INDEPENDENT_CODE=ON >/dev/null
        cmake --build "$tp/opus/build-android-$abi" -j"$jobs" >/dev/null
        cmake --install "$tp/opus/build-android-$abi" >/dev/null
    fi
done
fi

echo "Done."
