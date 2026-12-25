#!/bin/bash
# Deterministic containerized Samsung Tizen WASM E2E runner.
# Runs tools/e2e_tizen.py directly when Chromium is present (or inside xc-tizen-e2e:latest),
# or delegates to Podman via xc-tizen-e2e:latest on hosts without local Chromium.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/.." && pwd)

has_chromium() {
    command -v chromium >/dev/null 2>&1 || command -v chromium-browser >/dev/null 2>&1 || command -v google-chrome >/dev/null 2>&1
}

needs_browser=1
for arg in "$@"; do
    case "$arg" in
        -h|--help|--validate|--dry-run) needs_browser=0 ;;
    esac
done

if (( needs_browser == 0 )) || has_chromium || [[ -n ${XC_TIZEN_E2E_IN_CONTAINER:-} ]]; then
    exec python3 "$here/tools/e2e_tizen.py" "$@"
fi

if command -v podman >/dev/null 2>&1; then
    if ! podman image exists xc-tizen-e2e:latest >/dev/null 2>&1; then
        echo "Missing xc-tizen-e2e:latest; build it with:" >&2
        echo "  tools/containers.sh tizen-e2e up" >&2
        exit 1
    fi
    exec podman run --rm --shm-size=1g -v "$repo:$repo" -w "$here" \
        -e XC_TIZEN_E2E_IN_CONTAINER=1 \
        xc-tizen-e2e:latest python3 "$here/tools/e2e_tizen.py" "$@"
fi

echo "tools/e2e-tizen.sh requires Chromium locally or Podman with xc-tizen-e2e:latest" >&2
exit 1
