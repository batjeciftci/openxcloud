#!/bin/bash
# Host unit tests for pure domain/application logic and protocol wire helpers,
# plus the core include/OS/wire boundary check and Python unit/packaging/E2E checks.
# Uses incremental CMake + Ninja + CTest reusing compiled hexagonal xc_* libraries.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo"

ci/scripts/check-core-boundaries.sh .

CXX=${CXX:-clang++}
case "$CXX" in
    *clang++*) cc_for_cxx=${CXX//clang++/clang} ;;
    *g++*)     cc_for_cxx=${CXX//g++/gcc} ;;
    *)         cc_for_cxx=${CC:-cc} ;;
esac
cxx_tag=$(basename "$CXX" | tr -d '\n' | tr -c 'A-Za-z0-9._+-' '_')
build_dir="${XC_HOST_TEST_BUILD_DIR:-build/host-tests-${cxx_tag}}"
werror="${XC_WERROR:-OFF}"

gen_args=()
if command -v ninja >/dev/null 2>&1; then
    gen_args=(-G Ninja)
fi

need_configure=0
if [[ ! -f "$build_dir/CMakeCache.txt" ]]; then
    need_configure=1
elif [[ ${#gen_args[@]} -gt 0 && ! -f "$build_dir/build.ninja" ]]; then
    need_configure=1
elif [[ -f third_party/install-host/lib/libdatachannel.a ]] &&
     grep -q '^XC_HAVE_LIBDATACHANNEL:INTERNAL=OFF$' "$build_dir/CMakeCache.txt" 2>/dev/null; then
    need_configure=1
fi

if [[ $need_configure == 1 ]]; then
    cmake -S . -B "$build_dir" "${gen_args[@]}" \
        -DCMAKE_C_FLAGS="-O1 -g" \
        -DCMAKE_CXX_FLAGS="-O1 -g" \
        -DCMAKE_C_COMPILER="$cc_for_cxx" \
        -DCMAKE_CXX_COMPILER="$CXX" \
        -DXC_TARGET_PLATFORM=host \
        -DXC_BUILD_HOST_TESTS=ON \
        -DXC_WERROR="$werror"
elif [[ "$werror" == "ON" ]] && ! grep -q '^XC_WERROR:BOOL=ON$' "$build_dir/CMakeCache.txt" 2>/dev/null; then
    cmake -B "$build_dir" -DXC_WERROR=ON
elif [[ "$werror" == "OFF" ]] && ! grep -q '^XC_WERROR:BOOL=OFF$' "$build_dir/CMakeCache.txt" 2>/dev/null; then
    cmake -B "$build_dir" -DXC_WERROR=OFF
fi

jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
cmake --build "$build_dir" -j"$jobs"
ctest --test-dir "$build_dir" --output-on-failure -j"$jobs"

if command -v python3 >/dev/null 2>&1; then
    python3 ci/scripts/test_ci_routing.py
    python3 e2e/legacy/test_diagnostics_cli.py
    python3 e2e/legacy/test_e2e_beanjar.py
    python3 e2e/tizen/test_e2e_tizen.py
    python3 e2e/android/test_e2e_android.py
    python3 e2e/preview/test_preview_packaging.py
    python3 e2e/tizen/test_tizen_packaging.py
    python3 e2e/android/test_android_packaging.py
    python3 release/scripts/test_release_tools.py
    python3 e2e/cast/test_cast_receiver_e2e.py
fi
