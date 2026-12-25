#!/bin/bash
# Enforce hexagonal boundaries:
#  - core/ is pure C++17: no platform/adapter/OS headers, no OS/time/thread facilities, no wire terms
#  - app/tv/ is platform-agnostic: no webOS/Tizen or platform adapter headers, globals or macros
#  - adapters depend inward on core/ports+domain only; explicit shared composition edges are listed
#  - webos/adapters and tizen/adapters are platform groups: they may use their own group and only
#    explicitly allowed shared adapter edges, never another platform group
set -euo pipefail
root=$(cd "${1:-$(dirname "$0")/..}" && pwd)
core="$root/core"
app_tv="$root/app/tv"
adapters="$root/adapters"
webos_adapters="$root/webos/adapters"
fail=0

bad_include='(SDL|rtc/|curl/|nlohmann|ss4s|webos|tizen|sys/|unistd|dirent|fcntl|poll\.h|pthread\.h|signal\.h|semaphore\.h|netinet|arpa/|linux/|dlfcn|opus/|openssl|adapters/|app/)'
if grep -rnE "#include[[:space:]]*[<\"].*($bad_include)" "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: core/ includes a forbidden platform/adapter header" >&2
    fail=1
fi
if grep -rnE '\b(getenv|fopen|freopen|popen|socket|unlink|mkdir|fsync|clock_gettime|localtime_r|system|execv|fork)\s*\(' "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: core/ performs OS/file/network I/O" >&2
    fail=1
fi
if grep -rnE '#include[[:space:]]*[<\"](filesystem|thread|chrono|future|random|atomic|mutex|condition_variable|fstream|cstdio|ctime)' "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: core/ uses OS/time/thread/atomic I/O facilities (keep it pure and deterministic)" >&2
    fail=1
fi
if grep -rnE '"[^"]*(titleId|serverId|sessionPath|xgpuweb|transferUri|MRU|cloudgame_active)[^"]*"' "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: wire vocabulary leaked into core/" >&2
    fail=1
fi

bad_tv_include='(webos|tizen|ss4s|evdev|remote_input|input_evdev|gamepad_discovery|webos_luna|webos_network|webos_platform|webos_release|webos_screenshot|sdl_window|adapters/platform/|adapters/input/(evdev|remote)/)'
if [ -d "$app_tv" ]; then
    if grep -rnE "#include[[:space:]]*[<\"].*($bad_tv_include)" "$app_tv" --include='*.hpp' --include='*.cpp'; then
        echo "ERROR: app/tv/ includes a platform-specific header (keep the TV shell platform-agnostic)" >&2
        fail=1
    fi
    if grep -rnE '\b(g_modern_tv|g_bluetooth2_pairing|g_cloudgame_capable|luna_send|parse_bt_devices|open_browser_url|capture_screen_composite)\b|SDL_HINT_WEBOS|SDL_SCANCODE_WEBOS|SDL_WEBOS_CLOUDGAME_ACTIVE' "$app_tv" --include='*.hpp' --include='*.cpp'; then
        echo "ERROR: app/tv/ uses a platform global/helper directly (use ports::PlatformPort)" >&2
        fail=1
    fi
fi

# Adapter-inward rule: a file under adapters/<ring>/<module>/ may include another adapter module
# only for the explicit allowed composition/shared-utility edges below (documented in
# docs/HEXAGONAL.md). Platform groups (webos/adapters, tizen/adapters) are self-contained and may
# use shared adapters only through their explicit edges.
allowed_edges='adapters/transport/webrtc:adapters/protocol/xbox
adapters/protocol/update:adapters/protocol/xbox
adapters/transport/webrtc:adapters/media/timing
webos/adapters:adapters/media/timing
tizen/adapters:adapters/media/timing
tizen/adapters:adapters/protocol/xbox'

adapter_module() {
    case "$1" in
        adapters/*) printf '%s' "$1" | cut -d/ -f1-3 ;;
        webos/adapters/*) printf '%s' "webos/adapters" ;;
        tizen/adapters/*) printf '%s' "tizen/adapters" ;;
        *) printf '%s' "$1" ;;
    esac
}

adapter_edge_allowed() {
    grep -qxF "$1:$2" <<< "$allowed_edges"
}

adapter_roots=("$adapters")
[ -d "$webos_adapters" ] && adapter_roots+=("$webos_adapters")
[ -d "$root/tizen/adapters" ] && adapter_roots+=("$root/tizen/adapters")

while IFS= read -r -d '' file; do
    rel=${file#"$root"/}
    module=$(adapter_module "$rel")
    while IFS= read -r inc; do
        [ -n "$inc" ] || continue
        target_module=$(adapter_module "$inc")
        if [[ $rel == adapters/* ]]; then
            if [[ $inc == webos/* || $inc == tizen/* ]]; then
                echo "ERROR: $rel includes platform header $inc (shared adapters must stay platform-neutral)" >&2
                fail=1
            elif [ "$target_module" != "$module" ] && ! adapter_edge_allowed "$module" "$target_module"; then
                echo "ERROR: $rel includes sibling adapter header $inc ($module -> $target_module)" >&2
                fail=1
            fi
        elif [[ $rel == webos/adapters/* || $rel == tizen/adapters/* ]]; then
            platform=${rel%%/*}
            if [[ $inc == webos/* || $inc == tizen/* ]]; then
                target_platform=${inc%%/*}
                if [ "$target_platform" != "$platform" ]; then
                    echo "ERROR: $rel includes other-platform adapter header $inc" >&2
                    fail=1
                fi
            elif [[ $inc == adapters/* ]] && ! adapter_edge_allowed "$module" "$target_module"; then
                echo "ERROR: $rel includes shared adapter header $inc outside allowed edges ($module -> $target_module)" >&2
                fail=1
            fi
        fi
    done < <(grep -oE '#include[[:space:]]*"(adapters|webos|tizen)/[^"]+"' "$file" | sed -E 's/.*"([^"]+)"/\1/' || true)
done < <(find "${adapter_roots[@]}" \( -name '*.hpp' -o -name '*.cpp' \) -print0)

# Composition roots and every file under a platform group must stay inside that platform:
# webos/ can never include tizen/ and tizen/ can never include webos/.
for platform in webos tizen; do
    platform_dir="$root/$platform"
    [ -d "$platform_dir" ] || continue
    if [ "$platform" = webos ]; then other=tizen; else other=webos; fi
    while IFS= read -r -d '' file; do
        rel=${file#"$root"/}
        if grep -nE "#include[[:space:]]*[<\"].*${other}/" "$file" >/dev/null; then
            echo "ERROR: $rel includes other-platform header ${other}/" >&2
            fail=1
        fi
    done < <(find "$platform_dir" \( -name '*.hpp' -o -name '*.cpp' \) -print0)
done

exit $fail
