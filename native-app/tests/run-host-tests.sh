#!/bin/bash
# Host unit tests for pure domain/application logic and protocol wire helpers,
# plus the core include/OS/wire boundary check. No TV toolchain or SDL/curl/libdatachannel needed.
set -euo pipefail
cd "$(dirname "$0")/.."
tools/check-core-boundaries.sh .
CXX=${CXX:-clang++}
out=${TMPDIR:-/tmp}/xcloud-native-host-tests
"$CXX" -std=c++17 -Wall -Wextra -O1 -I . -I core \
    tests/test_xbox_protocol.cpp \
    core/application/catalog_use_case.cpp \
    adapters/protocol/xbox/xbox_protocol.cpp \
    adapters/input/evdev/gamepad_discovery.cpp \
    -I third_party/libdatachannel/deps/json/include -o "${out}-model"
"${out}-model"

"$CXX" -std=c++17 -Wall -Wextra -O1 -I . -I core \
    tests/test_application.cpp \
    core/application/catalog_use_case.cpp \
    adapters/ui/sdl/i18n.cpp -o "${out}-application"
"${out}-application"

"$CXX" -std=c++17 -Wall -Wextra -O1 -I . -I core -I third_party/ss4s/include \
    tests/test_media_sink.cpp -o "${out}-media-sink"
"${out}-media-sink"

"$CXX" -std=c++17 -Wall -Wextra -O1 -I . -I core \
    tests/test_network_policy.cpp -o "${out}-network"
"${out}-network"
