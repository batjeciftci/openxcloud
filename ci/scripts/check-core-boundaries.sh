#!/bin/bash
# Enforce hexagonal boundaries across the flat monorepo layout:
#  - packages/core/src/ is pure C++17: no platform/adapter/OS headers, no OS/time/thread facilities, no wire terms
#  - packages/shell/src/ is platform-agnostic: no webOS/Tizen/Android headers, globals, or macros
#  - packages/*/src/ stay platform-neutral (never include platforms/{webos,tizen,android,desktop})
#  - platforms/{webos,tizen,android,desktop}/ never include each other
set -euo pipefail
root=$(cd "${1:-$(dirname "$0")/../..}" && pwd)
core="$root/packages/core/src"
shell_src="$root/packages/shell/src"
packages_dir="$root/packages"
platforms_dir="$root/platforms"
fail=0

bad_include='(SDL|rtc/|curl/|nlohmann|ss4s|webos|tizen|android/|jni\.h|media/Ndk|sys/|unistd|dirent|fcntl|poll\.h|pthread\.h|signal\.h|semaphore\.h|netinet|arpa/|linux/|dlfcn|opus/|openssl|packages/|platforms/|adapters/|app/)'
if grep -rnE "#include[[:space:]]*[<\"].*($bad_include)" "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: packages/core/src/ includes a forbidden platform/adapter header" >&2
    fail=1
fi
if grep -rnE '\b(getenv|fopen|freopen|popen|socket|unlink|mkdir|fsync|clock_gettime|localtime_r|system|execv|fork)\s*\(' "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: packages/core/src/ performs OS/file/network I/O" >&2
    fail=1
fi
if grep -rnE '#include[[:space:]]*[<\"](filesystem|thread|chrono|future|random|atomic|mutex|condition_variable|fstream|cstdio|ctime)' "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: packages/core/src/ uses OS/time/thread/atomic I/O facilities (keep it pure and deterministic)" >&2
    fail=1
fi
if grep -rnE '"[^"]*(titleId|serverId|sessionPath|xgpuweb|transferUri|MRU|cloudgame_active)[^"]*"' "$core" --include='*.hpp' --include='*.cpp'; then
    echo "ERROR: wire vocabulary leaked into packages/core/src/" >&2
    fail=1
fi

bad_tv_include='(webos|tizen|android/|desktop/|jni\.h|media/Ndk|ss4s|evdev|remote_input|input_evdev|gamepad_discovery|webos_luna|webos_network|webos_platform|webos_release|webos_screenshot|sdl_window|platforms/)'
if [ -d "$shell_src" ]; then
    if grep -rnE "#include[[:space:]]*[<\"].*($bad_tv_include)" "$shell_src" --include='*.hpp' --include='*.cpp'; then
        echo "ERROR: packages/shell/src/ includes a platform-specific header (keep the TV shell platform-agnostic)" >&2
        fail=1
    fi
    if grep -rnE '\b(g_modern_tv|g_bluetooth2_pairing|g_cloudgame_capable|luna_send|parse_bt_devices|open_browser_url|capture_screen_composite)\b|SDL_HINT_WEBOS|SDL_SCANCODE_WEBOS|SDL_WEBOS_CLOUDGAME_ACTIVE' "$shell_src" --include='*.hpp' --include='*.cpp'; then
        echo "ERROR: packages/shell/src/ uses a platform global/helper directly (use ports::PlatformPort)" >&2
        fail=1
    fi
fi

# Shared packages must never include platform-specific headers.
for pkg_src in "$packages_dir"/*/src; do
    [ -d "$pkg_src" ] || continue
    if grep -rnE '#include[[:space:]]*[<"](platforms/|webos/|tizen/|android/|desktop/)' "$pkg_src" --include='*.hpp' --include='*.cpp'; then
        echo "ERROR: $pkg_src includes a platform-specific header (packages must stay platform-neutral)" >&2
        fail=1
    fi
done

# Composition roots and every file under a platform group must stay inside that platform:
# platforms/webos, platforms/tizen, platforms/android and platforms/desktop can never include each other.
for platform in webos tizen android desktop; do
    platform_dir="$platforms_dir/$platform"
    [ -d "$platform_dir" ] || continue
    for other in webos tizen android desktop; do
        [ "$other" = "$platform" ] && continue
        while IFS= read -r -d '' file; do
            rel=${file#"$root"/}
            if grep -nE "#include[[:space:]]*[<\"].*${other}/" "$file" >/dev/null; then
                echo "ERROR: $rel includes other-platform header ${other}/" >&2
                fail=1
            fi
        done < <(find "$platform_dir" \( -name '*.hpp' -o -name '*.cpp' \) -print0)
    done
done

exit $fail
