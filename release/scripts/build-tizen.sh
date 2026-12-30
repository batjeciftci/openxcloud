#!/bin/bash
# Build OpenXCloud for Samsung Tizen 5.5+ WebAssembly and package a signed .wgt.
# Usage: release/scripts/build-tizen.sh [version]   (default: repository VERSION)
# Runs inside xc-tizen-build:latest (Samsung Emscripten 1.39.4.7 + Tizen Studio CLI 5.6);
# on a host without emcc/tizen it re-executes itself through Podman with the image.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
here="$repo"

usage() {
    echo "usage: release/scripts/build-tizen.sh [version]" >&2
    exit 2
}
if [[ ${1:-} == "-h" || ${1:-} == "--help" ]]; then usage; fi

if ! command -v emcc >/dev/null 2>&1 || ! command -v tizen >/dev/null 2>&1; then
    if [[ -z ${XC_TIZEN_IN_CONTAINER:-} ]] && command -v podman >/dev/null 2>&1; then
        if ! podman image exists xc-tizen-build:latest >/dev/null 2>&1; then
            echo "Missing xc-tizen-build:latest; build it with:" >&2
            echo "  podman build -t xc-tizen-build:latest -f ci/containers/tizen-build.Containerfile ci/containers" >&2
            exit 1
        fi
        tp_mount=()
        tp_real=$(readlink -f "$repo/third_party" 2>/dev/null || true)
        if [[ -n $tp_real && $tp_real != "$repo/third_party" ]]; then
            tp_mount=(-v "$tp_real:$tp_real")
        fi
        exec podman run --rm -v "$repo:$repo" "${tp_mount[@]}" -w "$repo" -e XC_TIZEN_IN_CONTAINER=1 \
            xc-tizen-build:latest "$repo/release/scripts/build-tizen.sh" "$@"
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
    ci/scripts/fetch-deps.sh
fi

patches_dir="$here/platforms/tizen/patches"
patches_sha=$(cd "$patches_dir" && sha256sum -- *.patch | LC_ALL=C sort | sha256sum | cut -d' ' -f1)
common_patches_sha=$(cd "$here/ci/patches" && sha256sum -- *.patch | LC_ALL=C sort | sha256sum | cut -d' ' -f1)
deps_stamp="$tp/install-tizen/.xc-patches-sha"
deps_stamp_value=""
[[ -f $deps_stamp ]] && deps_stamp_value=$(cat "$deps_stamp")
common_stamp="$tp/install-tizen/.xc-common-patches-sha"
common_stamp_value=""
[[ -f $common_stamp ]] && common_stamp_value=$(cat "$common_stamp")
if [[ ! -f $tp/install-tizen/lib/libdatachannel.a || ! -f $tp/install-tizen/lib/libopus.a ||
      $deps_stamp_value != "$patches_sha" || $common_stamp_value != "$common_patches_sha" ]]; then
    echo "== Building Tizen third-party dependencies"
    ci/scripts/build-deps.sh tizen
fi

echo "== Configuring ($build)"
cmake -S "$here" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$here/platforms/tizen/toolchain.cmake" \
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

wasm_bin="$build/xcloud-tizen.wasm"
wasm_dis=${WASM_DIS:-$(command -v wasm-dis || true)}
if [[ -z $wasm_dis && -x /opt/emsdk/fastcomp/bin/wasm-dis ]]; then
    wasm_dis=/opt/emsdk/fastcomp/bin/wasm-dis
fi
wasm_as=${WASM_AS:-$(command -v wasm-as || true)}
if [[ -z $wasm_as && -x /opt/emsdk/fastcomp/bin/wasm-as ]]; then
    wasm_as=/opt/emsdk/fastcomp/bin/wasm-as
fi
if [[ -z $wasm_dis || -z $wasm_as ]]; then
    echo "Missing wasm-dis/wasm-as required to check $wasm_bin for i64.atomic opcodes" >&2
    exit 1
fi
# Binaryen folds i32.atomic.store(i32.wrap_i64(x)) in prebuilt libcurl-mt.bc's
# Curl_resolv_timeout (volatile int timeout clamp) into i64.atomic.store32, which
# Chromium 69 / Tizen 5.5 ARM32 V8 rejects. Lower only that 32-bit truncating store;
# all other i64.atomic.* opcodes fail the gate below.
tmp_wat=$(mktemp)
tmp_fixed_wat=$(mktemp)
tmp_wasm=$(mktemp)
trap 'rm -f "$tmp_wat" "$tmp_fixed_wat" "$tmp_wasm"' EXIT
"$wasm_dis" "$wasm_bin" -o "$tmp_wat"
if grep -q 'i64\.atomic\.store32' "$tmp_wat"; then
    echo "== Lowering spurious Binaryen i64.atomic.store32 to i32.atomic.store(i32.wrap_i64)"
    python3 - "$tmp_wat" "$tmp_fixed_wat" <<'PY'
import re, sys
src, dst = sys.argv[1], sys.argv[2]
text = open(src, encoding="utf-8").read()
pattern = re.compile(r"\(i64\.atomic\.store32((?:\s+(?:offset|align)=\d+)*)\s+")
out = []
pos = 0
count = 0
while True:
    m = pattern.search(text, pos)
    if not m:
        out.append(text[pos:])
        break
    out.append(text[pos:m.start()])
    attrs = m.group(1)
    j = m.end()
    children = []
    while len(children) < 2:
        while text[j].isspace():
            j += 1
        if text[j] != "(":
            raise SystemExit(f"Unexpected token while lowering i64.atomic.store32: {text[j:j+32]!r}")
        start = j
        depth = 0
        while True:
            ch = text[j]
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    j += 1
                    break
            j += 1
        children.append(text[start:j])
    while text[j].isspace():
        j += 1
    if text[j] != ")":
        raise SystemExit(f"Expected closing ')' for i64.atomic.store32: {text[j:j+32]!r}")
    j += 1
    out.append(f"(i32.atomic.store{attrs}\n {children[0]}\n (i32.wrap_i64\n  {children[1]}\n )\n)")
    pos = j
    count += 1
open(dst, "w", encoding="utf-8").write("".join(out))
print(f"Lowered {count} i64.atomic.store32 instruction(s)")
PY
    "$wasm_as" --mvp-features --enable-threads "$tmp_fixed_wat" -o "$tmp_wasm"
    chmod 0644 "$tmp_wasm"
    mv "$tmp_wasm" "$wasm_bin"
fi
echo "== Checking xcloud-tizen.wasm for forbidden i64.atomic opcodes and Chromium 69 post-MVP opcodes"
# Chromium 69 / V8 6.9 (Tizen 5.5) only supports WebAssembly MVP + threads (no i64.atomic,
# bulk memory, SIMD, sign-extension, saturating trunc, or reference types).
forbidden_wasm_re='(^|[[:space:](])(i64\.atomic|memory\.(copy|fill|init)|data\.drop|v128\.|i32\.extend(8|16)_s|i64\.extend(8|16|32)_s|(i32|i64)\.trunc_sat_(f32|f64)_(s|u)|ref\.(null|is_null|func))'
wasm_forbidden_matches=$("$wasm_dis" "$wasm_bin" | grep -nE "$forbidden_wasm_re" | grep -vE '^[0-9]+:[[:space:]]*\(data([[:space:]]|$)' || true)
rm -f "$tmp_wat" "$tmp_fixed_wat" "$tmp_wasm"
trap - EXIT
if [[ -n $wasm_forbidden_matches ]]; then
    wasm_forbidden_count=$(printf '%s\n' "$wasm_forbidden_matches" | wc -l | tr -d ' ')
    echo "ERROR: $wasm_bin contains $wasm_forbidden_count forbidden Chromium 69 WASM opcode(s) (unsupported on Tizen 5.5 V8 6.9):" >&2
    printf '%s\n' "$wasm_forbidden_matches" | head -n 20 >&2
    exit 1
fi
echo "Chromium 69 WASM opcode gate passed (0 forbidden matches)"

echo "== Staging web app"
stage="$here/build/stage-tizen"
rm -rf "$stage"
mkdir -p "$stage/licenses"
cp "$here"/platforms/tizen/app/* "$stage/"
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
