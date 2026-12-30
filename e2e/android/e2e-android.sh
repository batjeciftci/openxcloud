#!/bin/bash
# Containerized KVM-accelerated Android TV E2E runner.
# Runs tools/e2e_android.py directly when adb + emulator (or XC_ANDROID_E2E_IN_CONTAINER) are
# present, or delegates to Podman via xc-android-e2e:latest with /dev/kvm attached.
# Optional --from-beanjar extracts conf/ files read-only from the local Beanjar tv1 VM into
# gitignored .local/e2e-android/beanjar-conf/ (0700) without modifying the VM or printing tokens.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
here="$repo"
tv_state=${XC_TV_STATE:-$repo/.local/beanjar}

has_android_emulator() {
    command -v adb >/dev/null 2>&1 && command -v emulator >/dev/null 2>&1
}

extract_from_beanjar() {
    local dest="$repo/.local/e2e-android/beanjar-conf"
    local tv_name started_tv=0
    command -v podman >/dev/null 2>&1 || {
        echo "e2e-android: --from-beanjar requires podman" >&2
        exit 1
    }
    tv_name=$(XC_TV_STATE="$tv_state" "$repo/ci/scripts/containers.sh" tv name)
    if ! podman inspect -f '{{.State.Running}}' "$tv_name" 2>/dev/null | grep -qx true; then
        if [[ ! -d "$tv_state/vms/tv1" ]]; then
            echo "e2e-android: Beanjar VM tv1 not found under $tv_state/vms/tv1 (set XC_TV_STATE)" >&2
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
        echo "e2e-android: no conf/tokens.json found in Beanjar tv1 (checked preview and release app IDs)" >&2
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
            echo "e2e-android: failed to extract non-empty tokens.json from Beanjar tv1" >&2
            exit 1
        fi
        rmdir "$dest/cache" 2>/dev/null || true
        echo "e2e-android: extracted $count file(s) read-only into $dest"
    )
    trap - EXIT INT TERM
    cleanup_tv
}

from_beanjar=0
seen_seed_conf=0
has_tour=0
has_shot_flag=0
pass_args=()
for arg in "$@"; do
    case "$arg" in
        --from-beanjar) from_beanjar=1 ;;
        --seed-conf|--seed-conf=*)
            if (( seen_seed_conf )); then
                echo "e2e-android: duplicate --seed-conf option is not allowed" >&2
                exit 2
            fi
            seen_seed_conf=1
            pass_args+=("$arg")
            ;;
        --tour) has_tour=1; pass_args+=("$arg") ;;
        --screenshots|--assert-only|--no-screenshots) has_shot_flag=1; pass_args+=("$arg") ;;
        *) pass_args+=("$arg") ;;
    esac
done

if (( from_beanjar && seen_seed_conf )); then
    echo "e2e-android: --from-beanjar cannot be combined with --seed-conf" >&2
    exit 2
fi

if (( from_beanjar )); then
    extract_from_beanjar
    if (( ${#pass_args[@]} == 0 )); then
        exit 0
    fi
    if (( has_tour && ! has_shot_flag )); then
        pass_args=("--screenshots" "${pass_args[@]}")
    fi
    pass_args=("--seed-conf" "$repo/.local/e2e-android/beanjar-conf" "${pass_args[@]}")
fi

needs_emulator=1
for arg in "${pass_args[@]}"; do
    case "$arg" in
        -h|--help|--validate|--dry-run) needs_emulator=0 ;;
    esac
done

if [[ -n ${XC_ANDROID_E2E_IN_CONTAINER:-} ]] || ( (( needs_emulator == 0 )) && command -v aapt2 >/dev/null 2>&1 ) || ( (( needs_emulator == 1 )) && has_android_emulator ); then
    exec python3 "$repo/e2e/android/e2e_android.py" "${pass_args[@]}"
fi

if command -v podman >/dev/null 2>&1; then
    if ! podman image exists xc-android-e2e:latest >/dev/null 2>&1; then
        echo "Missing xc-android-e2e:latest; build it with:" >&2
        echo "  podman build -t xc-android-e2e:latest -f $repo/ci/containers/android-e2e.Containerfile $repo/ci/containers" >&2
        exit 1
    fi
    podman_args=(--rm --shm-size=1g -v "$repo:$repo" -w "$repo" -e XC_ANDROID_E2E_IN_CONTAINER=1)
    if [[ -e /dev/kvm ]]; then
        podman_args+=(--device /dev/kvm)
    fi
    exec podman run "${podman_args[@]}" xc-android-e2e:latest python3 "$repo/e2e/android/e2e_android.py" "${pass_args[@]}"
fi

echo "tools/e2e-android.sh requires adb+emulator locally or Podman with xc-android-e2e:latest" >&2
exit 1
