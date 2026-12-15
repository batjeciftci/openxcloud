#!/bin/bash
# Host unit tests for pure modules (cloud_model + input_state). No TV toolchain or third-party libs needed
# beyond the vendored nlohmann/json header from libdatachannel.
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-clang++}
out=${TMPDIR:-/tmp}/xcloud-native-host-tests
"$CXX" -std=c++17 -Wall -Wextra -O1 \
    -I tv/src -I third_party/libdatachannel/deps/json/include \
    tests/test_cloud_model.cpp tv/src/cloud_model.cpp -o "$out"
"$out"
