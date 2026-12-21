#!/bin/bash
# Enforce hexagonal boundaries:
#  - core/ is pure C++17: no platform/adapter/OS headers, no OS/time/thread facilities, no wire terms
#  - adapters depend inward on core/ports+domain only; one explicit adapter-to-adapter edge is allowed
#    (transport/webrtc composes protocol/xbox's session wire helpers).
set -euo pipefail
root=$(cd "${1:-$(dirname "$0")/..}" && pwd)
core="$root/core"
adapters="$root/adapters"
fail=0

bad_include='(SDL|rtc/|curl/|nlohmann|ss4s|sys/|unistd|dirent|fcntl|poll\.h|netinet|arpa/|linux/|dlfcn|opus/|openssl|adapters/|app/)'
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

# Adapter-inward rule: a file under adapters/<ring>/<module>/ may include another adapter module
# only for the explicit allowed composition/shared-utility edges below (documented in
# docs/HEXAGONAL.md).
allowed_edges='adapters/transport/webrtc:adapters/protocol/xbox
adapters/transport/webrtc:adapters/media/timing
adapters/platform/webos:adapters/media/timing'
while IFS= read -r -d '' file; do
    rel=${file#"$root"/}
    module=$(printf '%s' "$rel" | cut -d/ -f1-3)
    while IFS= read -r inc; do
        [ -n "$inc" ] || continue
        target=${inc#adapters/}
        target_module="adapters/$(printf '%s' "$target" | cut -d/ -f1-2)"
        if [ "$target_module" != "$module" ]; then
            edge="$module:$target_module"
            if ! grep -qxF "$edge" <<< "$allowed_edges"; then
                echo "ERROR: $rel includes sibling adapter header $inc ($module -> $target_module)" >&2
                fail=1
            fi
        fi
    done < <(grep -oE '#include[[:space:]]*"adapters/[^"]+"' "$file" | sed -E 's/.*"(adapters\/[^"]+)"/\1/' || true)
done < <(find "$adapters" \( -name '*.hpp' -o -name '*.cpp' \) -print0)

exit $fail
