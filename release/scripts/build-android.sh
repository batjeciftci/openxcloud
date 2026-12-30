#!/bin/bash
# Build OpenXCloud for Android & Android TV (minSdk 21, targetSdk 36) and package signed APKs.
# Usage: release/scripts/build-android.sh [version] [--abi <abi1,abi2,...>] [--release] [--debug] [--all-variants]
# Runs inside xc-android-build:latest; on a host without Android NDK/build-tools it re-executes
# itself through Podman automatically.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
here="$repo"

usage() {
    echo "usage: release/scripts/build-android.sh [version] [--abi armeabi-v7a,arm64-v8a,x86_64] [--release|--debug|--all-variants]" >&2
    exit 2
}

version=""
abis_arg="armeabi-v7a,arm64-v8a,x86_64"
build_release=0
build_debug=0
orig_args=("$@")

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help) usage ;;
        --abi)
            [[ $# -ge 2 ]] || usage
            abis_arg=$2
            shift 2
            ;;
        --abi=*)
            abis_arg=${1#*=}
            shift
            ;;
        --release)
            build_release=1
            shift
            ;;
        --debug)
            build_debug=1
            shift
            ;;
        --all-variants)
            build_release=1
            build_debug=1
            shift
            ;;
        -*)
            echo "Unknown option: $1" >&2
            usage
            ;;
        *)
            if [[ -z $version ]]; then
                version=$1
                shift
            else
                echo "Unexpected argument: $1" >&2
                usage
            fi
            ;;
    esac
done
if [[ $build_release == 0 && $build_debug == 0 ]]; then
    build_release=1
fi

if ! command -v aapt2 >/dev/null 2>&1 || [[ -z ${ANDROID_NDK_HOME:-} ]]; then
    if [[ -z ${XC_ANDROID_IN_CONTAINER:-} ]] && command -v podman >/dev/null 2>&1; then
        if ! podman image exists xc-android-build:latest >/dev/null 2>&1; then
            echo "Missing xc-android-build:latest; build it with:" >&2
            echo "  podman build -t xc-android-build:latest -f ci/containers/android-build.Containerfile ci/containers" >&2
            exit 1
        fi
        tp_mount=()
        tp_real=$(readlink -f "$repo/third_party" 2>/dev/null || true)
        if [[ -n $tp_real && $tp_real != "$repo/third_party" ]]; then
            tp_mount=(-v "$tp_real:$tp_real")
        fi
        exec podman run --rm -v "$repo:$repo" "${tp_mount[@]}" -w "$repo" -e XC_ANDROID_IN_CONTAINER=1 \
            -e XC_ANDROID_KEYSTORE="${XC_ANDROID_KEYSTORE:-}" \
            -e XC_ANDROID_KEYSTORE_PASS="${XC_ANDROID_KEYSTORE_PASS:-}" \
            -e XC_ANDROID_KEY_ALIAS="${XC_ANDROID_KEY_ALIAS:-}" \
            -e XC_ANDROID_KEY_PASS="${XC_ANDROID_KEY_PASS:-}" \
            -e XC_GOOGLE_CAST_APP_ID="${XC_GOOGLE_CAST_APP_ID:-}" \
            xc-android-build:latest "$repo/release/scripts/build-android.sh" "${orig_args[@]}"
    fi
    echo "tools/build-android.sh requires the xc-android-build:latest container (or Android NDK + SDK build-tools)" >&2
    exit 1
fi

cd "$here"
version=${version:-$(cat "$repo/VERSION")}
if [[ ! $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Invalid version '$version' (expected X.Y.Z)" >&2
    exit 1
fi
IFS='.' read -r v_maj v_min v_pat <<< "$version"
version_code=$((10#$v_maj * 10000 + 10#$v_min * 100 + 10#$v_pat))

abis_space=${abis_arg//,/ }
read -r -a abis <<< "$abis_space"
if [[ ${#abis[@]} -eq 0 ]]; then
    echo "At least one ABI must be specified" >&2
    exit 1
fi

ndk=${ANDROID_NDK_HOME}
toolchain="$ndk/build/cmake/android.toolchain.cmake"
strip_bin="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
platform_jar=${ANDROID_PLATFORM_JAR:-${ANDROID_HOME}/platforms/android-36/android.jar}
font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
font_bold=/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf
ca_bundle=/etc/ssl/certs/ca-certificates.crt
sdl_java_patch="$here/platforms/android/patches/sdl2-android-java.patch"
tp="$here/third_party"
jobs=$(nproc 2>/dev/null || echo 4)

for req in "$toolchain" "$platform_jar" "$font" "$font_bold" "$ca_bundle" "$sdl_java_patch"; do
    if [[ ! -f $req ]]; then
        echo "Missing required build file: $req" >&2
        exit 1
    fi
done

if [[ ! -d $tp/libdatachannel || ! -d $tp/opus || ! -d $tp/stb || ! -d $tp/qrcodegen || \
      ! -d $tp/openssl || ! -d $tp/curl || ! -d $tp/sdl2 ]]; then
    ci/scripts/fetch-deps.sh android
fi

common_patches_sha=$(cd "$here/ci/patches" && sha256sum -- *.patch | LC_ALL=C sort | sha256sum | cut -d' ' -f1)
missing_abis=()
for abi in "${abis[@]}"; do
    p="$tp/install-android/$abi/lib"
    common_stamp="$tp/install-android/$abi/.xc-common-patches-sha"
    if [[ ! -f $p/libssl.a || ! -f $p/libcrypto.a || ! -f $p/libcurl.a || \
          ! -f $p/libSDL2.so || ! -f $p/libdatachannel.a || ! -f $p/libopus.a || \
          "$(cat "$common_stamp" 2>/dev/null || true)" != "$common_patches_sha" ]]; then
        missing_abis+=("$abi")
    fi
done
if [[ ${#missing_abis[@]} -gt 0 ]]; then
    echo "== Building Android third-party dependencies for: ${missing_abis[*]}"
    ci/scripts/build-deps.sh android "${missing_abis[*]}"
fi

libs_stage="$here/build/android-libs"
rm -rf "$libs_stage"
mkdir -p "$libs_stage"

for abi in "${abis[@]}"; do
    case "$abi" in
        armeabi-v7a) stl_triple=arm-linux-androideabi ;;
        arm64-v8a)   stl_triple=aarch64-linux-android ;;
        x86_64)      stl_triple=x86_64-linux-android ;;
        *)
            echo "Unsupported ABI: $abi" >&2
            exit 1
            ;;
    esac
    bdir="$here/build/android-$abi"
    echo "== Building native libmain.so ($abi)"
    cast_app_id_cmake_arg=(-UXC_GOOGLE_CAST_APP_ID)
    if [[ -n ${XC_GOOGLE_CAST_APP_ID:-} ]]; then
        cast_app_id_cmake_arg=(-DXC_GOOGLE_CAST_APP_ID="${XC_GOOGLE_CAST_APP_ID}")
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
    cmake -S "$here" -B "$bdir" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
        -DANDROID_ABI="$abi" \
        -DANDROID_PLATFORM=android-21 \
        -DANDROID_STL=c++_shared \
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
        -DXC_TARGET_PLATFORM=android \
        -DXC_APP_VERSION="$version" \
        "${cast_app_id_cmake_arg[@]}" \
        "${ccache_cmake_args[@]}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" \
        -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG"
    cmake --build "$bdir" --target main -j"$jobs"

    out_abi="$libs_stage/$abi"
    mkdir -p "$out_abi"
    cp "$bdir/libs/$abi/libmain.so" "$out_abi/libmain.so"
    cp "$tp/install-android/$abi/lib/libSDL2.so" "$out_abi/libSDL2.so"
    stl_so="$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/$stl_triple/libc++_shared.so"
    cp "$stl_so" "$out_abi/libc++_shared.so"
    "$strip_bin" --strip-all "$out_abi/libmain.so"
    "$strip_bin" --strip-unneeded "$out_abi/libSDL2.so" "$out_abi/libc++_shared.so"
    dynsym=$("$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm" -D --defined-only "$out_abi/libmain.so")
    for sym in SDL_main Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetVideoSurface Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetSafeInsets Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetExternalDisplayState; do
        if ! grep -qw "$sym" <<< "$dynsym"; then
            echo "ERROR: $out_abi/libmain.so is missing required exported symbol $sym" >&2
            exit 1
        fi
    done
    undef=$("$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm" -D -u "$out_abi/libmain.so")
    if [[ -z $undef ]]; then
        echo "ERROR: $out_abi/libmain.so dynamic undefined symbol scan returned empty output" >&2
        exit 1
    fi
    if grep -qw "AMediaCodec_setOutputSurface" <<< "$undef"; then
        echo "ERROR: $out_abi/libmain.so carries a direct undefined reference to AMediaCodec_setOutputSurface (breaks minSdk 21; load via dlsym)" >&2
        exit 1
    fi
done

ks=${XC_ANDROID_KEYSTORE:-${XC_ANDROID_DEV_KEYSTORE:-/opt/openxcloud-keys/dev.keystore}}
ks_pass=${XC_ANDROID_KEYSTORE_PASS:-openxcloud-dev}
ks_alias=${XC_ANDROID_KEY_ALIAS:-openxcloud-dev}
key_pass=${XC_ANDROID_KEY_PASS:-$ks_pass}
if [[ ! -f $ks ]]; then
    echo "Missing Android signing keystore: $ks" >&2
    exit 1
fi

package_variant() {
    local variant=$1
    local is_debug=false
    local out_apk="$here/dist/OpenXCloud_${version}_android.apk"
    if [[ $variant == debug ]]; then
        is_debug=true
        out_apk="$here/dist/OpenXCloud_${version}_android-debug.apk"
    fi

    echo "== Packaging Android APK ($variant -> $(basename "$out_apk"))"
    local stage="$here/build/stage-android-$variant"
    rm -rf "$stage"
    mkdir -p "$stage/assets/fonts" "$stage/assets/licenses" "$stage/gen_java" "$stage/classes" "$stage/dex"

    cp "$here/platforms/android/app/src/main/assets/logo.png" "$stage/assets/logo.png"
    cp "$font" "$stage/assets/fonts/DejaVuSans.ttf"
    cp "$font_bold" "$stage/assets/fonts/DejaVuSans-Bold.ttf"
    cp "$ca_bundle" "$stage/assets/ca-certificates.crt"
    cp "$here/THIRD_PARTY_NOTICES.md" "$stage/assets/THIRD_PARTY_NOTICES.md"
    cp "$here"/licenses/* "$stage/assets/licenses/"
    cp "$here/LICENSE" "$stage/assets/licenses/xcloud-native-LICENSE.txt"

    python3 - "$here/platforms/android/app/src/main/AndroidManifest.xml" "$stage/AndroidManifest.xml" \
        "$version" "$version_code" "$is_debug" <<'PY'
import re, sys
src, dst, version, vcode, is_debug = sys.argv[1:]
text = open(src, encoding="utf-8").read()
text = re.sub(r'android:versionCode="[^"]+"', f'android:versionCode="{vcode}"', text, count=1)
text = re.sub(r'android:versionName="[^"]+"', f'android:versionName="{version}"', text, count=1)
text = re.sub(r'android:debuggable="[^"]+"', f'android:debuggable="{is_debug}"', text, count=1)
open(dst, "w", encoding="utf-8").write(text)
PY

    aapt2 compile --dir "$here/platforms/android/app/src/main/res" -o "$stage/compiled_res.zip"
    aapt2 link \
        -I "$platform_jar" \
        --manifest "$stage/AndroidManifest.xml" \
        -A "$stage/assets" \
        --min-sdk-version 21 \
        --target-sdk-version 36 \
        --version-code "$version_code" \
        --version-name "$version" \
        --java "$stage/gen_java" \
        -o "$stage/base.apk" \
        "$stage/compiled_res.zip"

    mkdir -p "$stage/gen_java/io/github/batjeciftci/openxcloud"
    cat > "$stage/gen_java/io/github/batjeciftci/openxcloud/BuildConfig.java" <<EOF
package io.github.batjeciftci.openxcloud;

public final class BuildConfig {
    public static final boolean DEBUG = ${is_debug};
    public static final String APPLICATION_ID = "io.github.batjeciftci.openxcloud";
    public static final String BUILD_TYPE = "${variant}";
    public static final int VERSION_CODE = ${version_code};
    public static final String VERSION_NAME = "${version}";
}
EOF

    # Stage a clean copy of SDL2 Java glue and apply Android 14+/TV patches without mutating third_party/.
    mkdir -p "$stage/sdl_java/org/libsdl/app"
    cp "$tp/sdl2/android-project/app/src/main/java/org/libsdl/app/"*.java "$stage/sdl_java/org/libsdl/app/"
    patch -p1 --batch --forward -d "$stage/sdl_java" < "$sdl_java_patch"

    mapfile -t java_sources < <(
        find "$stage/sdl_java/org/libsdl/app" \
             "$here/platforms/android/app/src/main/java" \
             "$stage/gen_java" \
             -name '*.java' | sort
    )
    javac --release 8 -Xlint:-options -classpath "$platform_jar" -d "$stage/classes" "${java_sources[@]}"

    mapfile -t class_files < <(find "$stage/classes" -name '*.class' | sort)
    d8 --min-api 21 --lib "$platform_jar" --output "$stage/dex" "${class_files[@]}"

    # Assemble APK: preserve aapt2 entries, add classes.dex (deflated) and native .so libs (stored uncompressed for 16 KB alignment).
    python3 - "$stage/base.apk" "$stage/dex/classes.dex" "$libs_stage" "$stage/assembled.apk" <<'PY'
import os, sys, zipfile
base_apk, dex_path, libs_dir, out_apk = sys.argv[1:]
with zipfile.ZipFile(base_apk, "r") as zin, zipfile.ZipFile(out_apk, "w") as zout:
    for item in zin.infolist():
        data = zin.read(item.filename)
        zi = zipfile.ZipInfo(item.filename, date_time=(2025, 1, 1, 0, 0, 0))
        zi.compress_type = item.compress_type
        zout.writestr(zi, data)
    dex_info = zipfile.ZipInfo("classes.dex", date_time=(2025, 1, 1, 0, 0, 0))
    dex_info.compress_type = zipfile.ZIP_DEFLATED
    zout.writestr(dex_info, open(dex_path, "rb").read())
    for root, _, files in sorted(os.walk(libs_dir)):
        for fname in sorted(files):
            full = os.path.join(root, fname)
            rel = os.path.relpath(full, libs_dir).replace(os.sep, "/")
            zi = zipfile.ZipInfo(f"lib/{rel}", date_time=(2025, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_STORED
            zout.writestr(zi, open(full, "rb").read())
PY

    zipalign -f -P 16 4 "$stage/assembled.apk" "$stage/aligned.apk"
    zipalign -c -P 16 4 "$stage/aligned.apk"

    mkdir -p "$here/dist"
    rm -f "$out_apk" "${out_apk}.idsig"
    apksigner sign \
        --ks "$ks" \
        --ks-pass "pass:$ks_pass" \
        --ks-key-alias "$ks_alias" \
        --key-pass "pass:$key_pass" \
        --v1-signing-enabled true \
        --v2-signing-enabled true \
        --v3-signing-enabled true \
        --out "$out_apk" \
        "$stage/aligned.apk"
    rm -f "${out_apk}.idsig"

    apksigner verify --print-certs "$out_apk" >/dev/null
    ls -lh "$out_apk"
    sha256sum "$out_apk"
}

if [[ $build_release == 1 ]]; then
    package_variant release
fi
if [[ $build_debug == 1 ]]; then
    package_variant debug
fi

echo "== Done"
