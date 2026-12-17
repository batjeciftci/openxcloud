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
    adapters/protocol/xbox/artwork_client.cpp \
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

"$CXX" -std=c++17 -Wall -Wextra -O1 -I . -I core \
    -I third_party/libdatachannel/deps/json/include \
    tests/test_update_check.cpp \
    core/application/update_check.cpp \
    adapters/protocol/update/homebrew_manifest.cpp \
    adapters/storage/file/settings_store.cpp \
    adapters/ui/sdl/i18n.cpp \
    -o "${out}-update"
"${out}-update"

"$CXX" -std=c++17 -Wall -Wextra -O1 -pthread -I . -I core \
    tests/test_diagnostics.cpp \
    core/application/diagnostics_redaction.cpp \
    core/application/ui_automation.cpp \
    adapters/diagnostics/local/diagnostics_protocol.cpp \
    adapters/diagnostics/local/diagnostics_ring.cpp \
    adapters/diagnostics/local/diagnostics_local.cpp \
    -o "${out}-diagnostics"
"${out}-diagnostics"

if command -v python3 >/dev/null 2>&1; then
    python3 tests/test_diagnostics_cli.py
    python3 tests/test_preview_packaging.py
fi
