#!/bin/bash
# Host unit tests for pure domain/application logic and protocol wire helpers,
# plus the core include/OS/wire boundary check. No TV toolchain or SDL/curl/libdatachannel needed.
set -euo pipefail
cd "$(dirname "$0")/.."
tools/check-core-boundaries.sh .
CXX=${CXX:-clang++}
out=${TMPDIR:-/tmp}/xcloud-native-host-tests
cxx_flags=(-std=c++17 -Wall -Wextra -O1 -pipe)
compile_pids=()
compile() {
    local name=$1
    shift
    "$CXX" "${cxx_flags[@]}" "$@" -o "${out}-${name}" &
    compile_pids+=("$!")
}
compile model -I . -I core \
    tests/test_xbox_protocol.cpp \
    core/application/catalog_use_case.cpp \
    adapters/protocol/xbox/artwork_client.cpp \
    adapters/protocol/xbox/social_client.cpp \
    adapters/protocol/xbox/xbox_protocol.cpp \
    adapters/protocol/xbox/xbox_session_wire.cpp \
    adapters/protocol/xbox/xbox_input_codec.cpp \
    adapters/protocol/xbox/xbox_h264.cpp \
    webos/adapters/evdev/gamepad_discovery.cpp \
    -I third_party/libdatachannel/deps/json/include
compile application -I . -I core -pthread \
    tests/test_application.cpp \
    core/application/background_policy.cpp \
    core/application/catalog_use_case.cpp \
    adapters/ui/sdl/i18n.cpp
compile startup-cache -I . -I core -pthread \
    -I third_party/libdatachannel/deps/json/include \
    tests/test_startup_cache.cpp \
    core/application/catalog_use_case.cpp \
    core/application/startup_cache.cpp \
    adapters/storage/file/startup_cache_store.cpp \
    adapters/ui/sdl/artwork.cpp
compile media-sink -I . -I core -I third_party/ss4s/include -pthread \
    tests/test_media_sink.cpp
compile network -I . -I core \
    tests/test_network_policy.cpp
compile media-queue -I . -I core -pthread \
    tests/test_media_queue.cpp
compile update -I . -I core \
    -I third_party/libdatachannel/deps/json/include \
    tests/test_update_check.cpp \
    core/application/background_policy.cpp \
    core/application/update_check.cpp \
    adapters/protocol/update/homebrew_manifest.cpp \
    adapters/storage/file/settings_store.cpp \
    adapters/ui/sdl/i18n.cpp
compile diagnostics -I . -I core -pthread \
    tests/test_diagnostics.cpp \
    core/application/diagnostics_redaction.cpp \
    core/application/ui_automation.cpp \
    adapters/diagnostics/local/diagnostics_protocol.cpp \
    adapters/diagnostics/local/diagnostics_ring.cpp \
    adapters/diagnostics/local/diagnostics_local.cpp
compile ui-shape -I . \
    tests/test_ui_shape.cpp
compile ui-cache -I . \
    tests/test_ui_cache.cpp
compile log-queue -I . -I core -pthread \
    tests/test_log_queue.cpp
compile session-teardown -I . -I core -pthread \
    tests/test_session_teardown.cpp \
    adapters/transport/webrtc/session_teardown.cpp
compile input -I . -I core -pthread \
    -I third_party/libdatachannel/deps/json/include \
    tests/test_input.cpp \
    webos/adapters/evdev/evdev_mapping.cpp \
    adapters/input/controller/controller_input_router.cpp \
    adapters/transport/webrtc/input_transport.cpp \
    adapters/protocol/xbox/xbox_protocol.cpp \
    adapters/protocol/xbox/xbox_session_wire.cpp \
    adapters/protocol/xbox/xbox_input_codec.cpp \
    adapters/protocol/xbox/xbox_h264.cpp
compile evdev-lifecycle -I . -I core -pthread \
    tests/test_evdev_lifecycle.cpp \
    webos/adapters/evdev/input_evdev.cpp \
    webos/adapters/evdev/evdev_mapping.cpp \
    webos/adapters/evdev/gamepad_discovery.cpp
compile webos-release -I . -I core \
    tests/test_webos_release.cpp
compile tizen -I . -I core \
    tests/test_tizen.cpp \
    tizen/adapters/tizen_input_map.cpp \
    tizen/adapters/tizen_platform_info.cpp
have_rtp=0
if [[ -f third_party/install-host/lib/libdatachannel.a ]]; then
    have_rtp=1
    compile rtp-recovery -I . -I core -pthread \
        -I third_party/install-host/include \
        -I third_party/libdatachannel/deps/json/include \
        tests/test_rtp_recovery.cpp adapters/transport/webrtc/rtp_recovery.cpp \
        -Wl,--start-group \
        third_party/install-host/lib/libdatachannel.a \
        third_party/install-host/lib/libusrsctp.a \
        third_party/install-host/lib/libsrtp2.a \
        third_party/install-host/lib/libjuice.a \
        -Wl,--end-group -lssl -lcrypto -lz -ldl
    compile rtp-receive -I . -I core -pthread \
        -I third_party/install-host/include \
        -I third_party/libdatachannel/deps/json/include \
        tests/test_rtp_receive_pipeline.cpp \
        adapters/transport/webrtc/rtp_receive_pipeline.cpp \
        adapters/transport/webrtc/rtp_recovery.cpp \
        -Wl,--start-group \
        third_party/install-host/lib/libdatachannel.a \
        third_party/install-host/lib/libusrsctp.a \
        third_party/install-host/lib/libsrtp2.a \
        third_party/install-host/lib/libjuice.a \
        -Wl,--end-group -lssl -lcrypto -lz -ldl
else
    echo "Skipping RTP recovery/pipeline host tests: third_party/install-host/lib/libdatachannel.a missing" >&2
fi

build_failed=0
for pid in "${compile_pids[@]}"; do
    if ! wait "$pid"; then build_failed=1; fi
done
if [[ $build_failed != 0 ]]; then
    echo "Host test compilation failed" >&2
    exit 1
fi

run_test() {
    local name=$1
    echo "-- ${name}"
    "${out}-${name}"
}
run_test model
run_test application
run_test startup-cache
run_test media-sink
run_test network
run_test media-queue
run_test update
run_test diagnostics
run_test ui-shape
run_test ui-cache
run_test log-queue
run_test session-teardown
run_test evdev-lifecycle
run_test webos-release
run_test tizen
run_test input
[[ $have_rtp == 1 ]] && run_test rtp-recovery
[[ $have_rtp == 1 ]] && run_test rtp-receive

if command -v python3 >/dev/null 2>&1; then
    python3 tests/test_diagnostics_cli.py
    python3 tests/test_e2e_beanjar.py
    python3 tests/test_e2e_tizen.py
    python3 tests/test_preview_packaging.py
    python3 tests/test_tizen_packaging.py
    python3 tests/test_release_tools.py
fi
