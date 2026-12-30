#!/bin/bash
# Deterministic containerized Samsung Tizen WASM E2E runner.
# Runs tools/e2e_tizen.py directly when Chromium is present (or inside xc-tizen-e2e:latest),
# or delegates to Podman via xc-tizen-e2e:latest on hosts without local Chromium.
# Optional --from-beanjar extracts conf/ files read-only from the local Beanjar tv1 VM into
# gitignored .local/e2e-tizen/beanjar-conf/ (0700) without modifying the VM or printing tokens.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
here="$repo"
tv_state=${XC_TV_STATE:-$repo/.local/beanjar}

has_chromium() {
    command -v chromium >/dev/null 2>&1 || command -v chromium-browser >/dev/null 2>&1 || command -v google-chrome >/dev/null 2>&1
}

extract_from_beanjar() {
    local dest="$repo/.local/e2e-tizen/beanjar-conf"
    local tv_name started_tv=0
    command -v podman >/dev/null 2>&1 || {
        echo "e2e-tizen: --from-beanjar requires podman" >&2
        exit 1
    }
    tv_name=$(XC_TV_STATE="$tv_state" "$repo/ci/scripts/containers.sh" tv name)
    if ! podman inspect -f '{{.State.Running}}' "$tv_name" 2>/dev/null | grep -qx true; then
        if [[ ! -d "$tv_state/vms/tv1" ]]; then
            echo "e2e-tizen: Beanjar VM tv1 not found under $tv_state/vms/tv1 (set XC_TV_STATE)" >&2
            exit 1
        fi
        XC_TV_STATE="$tv_state" "$repo/ci/scripts/containers.sh" tv up >/dev/null
        started_tv=1
    fi
    cleanup_tv() {
        if (( started_tv )); then
            XC_TV_STATE="$tv_state" "$repo/ci/scripts/containers.sh" tv down >/dev/null 2>&1 || true
            started_tv=0
        fi
    }
    trap cleanup_tv EXIT
    trap 'cleanup_tv; exit 130' INT
    trap 'cleanup_tv; exit 143' TERM

    local base_dir=""
    local app_id
    for app_id in io.github.batjeciftci.openxcloud.preview io.github.batjeciftci.openxcloud; do
        local candidate="/media/developer/apps/usr/palm/applications/$app_id/conf"
        if podman exec "$tv_name" beanjar shell tv1 -- sh -c "[ -f '$candidate/tokens.json' ]" >/dev/null 2>&1; then
            base_dir="$candidate"
            break
        fi
    done
    if [[ -z "$base_dir" ]]; then
        echo "e2e-tizen: no conf/tokens.json found in Beanjar tv1 (checked preview and release app IDs)" >&2
        exit 1
    fi

    (
        umask 077
        rm -rf "$dest"
        mkdir -p "$dest/cache"
        chmod 700 "$dest" "$dest/cache"
        local count=0
        local rel
        for rel in tokens.json settings.json cache/startup.json cache/startup-avatar.bin; do
            if podman exec "$tv_name" beanjar shell tv1 -- sh -c "[ -f '$base_dir/$rel' ]" >/dev/null 2>&1; then
                if podman exec "$tv_name" beanjar shell tv1 -- cat "$base_dir/$rel" >"$dest/$rel"; then
                    chmod 600 "$dest/$rel"
                    count=$((count + 1))
                else
                    rm -f "$dest/$rel"
                fi
            fi
        done
        if [[ ! -s "$dest/tokens.json" ]]; then
            rm -rf "$dest"
            echo "e2e-tizen: failed to extract non-empty tokens.json from Beanjar tv1" >&2
            exit 1
        fi
        rmdir "$dest/cache" 2>/dev/null || true
        echo "e2e-tizen: extracted $count file(s) read-only into $dest"
    )
    trap - EXIT INT TERM
    cleanup_tv
}

from_beanjar=0
seen_seed_conf=0
has_tour=0
has_live_auth=0
has_shot_flag=0
pass_args=()
for arg in "$@"; do
    case "$arg" in
        --from-beanjar) from_beanjar=1 ;;
        --seed-conf|--seed-conf=*)
            if (( seen_seed_conf )); then
                echo "e2e-tizen: duplicate --seed-conf option is not allowed" >&2
                exit 2
            fi
            seen_seed_conf=1
            pass_args+=("$arg")
            ;;
        --tour) has_tour=1; pass_args+=("$arg") ;;
        --live-auth) has_live_auth=1; pass_args+=("$arg") ;;
        --screenshots|--assert-only|--no-screenshots) has_shot_flag=1; pass_args+=("$arg") ;;
        *) pass_args+=("$arg") ;;
    esac
done

if (( from_beanjar && seen_seed_conf )); then
    echo "e2e-tizen: --from-beanjar cannot be combined with --seed-conf" >&2
    exit 2
fi

if (( from_beanjar )); then
    extract_from_beanjar
    if (( ${#pass_args[@]} == 0 )); then
        exit 0
    fi
    if (( has_tour && ! has_live_auth )); then
        pass_args=("--live-auth" "${pass_args[@]}")
    fi
    if (( has_tour && ! has_shot_flag )); then
        pass_args=("--screenshots" "${pass_args[@]}")
    fi
    pass_args=("--seed-conf" "$repo/.local/e2e-tizen/beanjar-conf" "${pass_args[@]}")
fi

needs_browser=1
for arg in "${pass_args[@]}"; do
    case "$arg" in
        -h|--help|--validate|--dry-run) needs_browser=0 ;;
    esac
done

if (( needs_browser == 0 )) || has_chromium || [[ -n ${XC_TIZEN_E2E_IN_CONTAINER:-} ]]; then
    exec python3 "$repo/e2e/tizen/e2e_tizen.py" "${pass_args[@]}"
fi

if command -v podman >/dev/null 2>&1; then
    if ! podman image exists xc-tizen-e2e:latest >/dev/null 2>&1; then
        echo "Missing xc-tizen-e2e:latest; build it with:" >&2
        echo "  ci/scripts/containers.sh tizen-e2e up" >&2
        exit 1
    fi
    exec podman run --rm --shm-size=1g -v "$repo:$repo" -w "$repo" \
        -e XC_TIZEN_E2E_IN_CONTAINER=1 \
        xc-tizen-e2e:latest python3 "$repo/e2e/tizen/e2e_tizen.py" "${pass_args[@]}"
fi

echo "tools/e2e-tizen.sh requires Chromium locally or Podman with xc-tizen-e2e:latest" >&2
exit 1
