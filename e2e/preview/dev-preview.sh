#!/bin/bash
# Fast local preview feedback loop: incremental webOS preview build, side-by-side install,
# optional launch/log pull, and optional watch mode. Run from anywhere; paths resolve to native-app/.
# Usage:
#   tools/dev-preview.sh [--version NEXT_VERSION] [--host HOST] [--key PATH] [--no-install]
#                        [--no-launch] [--logs] [--watch]
# NEXT_VERSION defaults to the next patch after repository VERSION; the generated IPK filename
# and watermark append the current -preview-YYYYMMDD-HHMMSS suffix.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo"

version=""
host=${TV_HOST:-tv}
key=${TV_KEY:-}
install=1
launch=1
logs=0
watch=0
while (($# > 0)); do
    case "$1" in
        --version)
            [[ $# -ge 2 ]] || { echo "--version needs a value" >&2; exit 2; }
            version=$2
            shift 2
            ;;
        --host)
            [[ $# -ge 2 ]] || { echo "--host needs a value" >&2; exit 2; }
            host=$2
            shift 2
            ;;
        --key)
            [[ $# -ge 2 ]] || { echo "--key needs a value" >&2; exit 2; }
            key=$2
            shift 2
            ;;
        --no-install) install=0; shift ;;
        --no-launch) launch=0; shift ;;
        --logs) logs=1; shift ;;
        --watch) watch=1; shift ;;
        -h|--help)
            sed -n '2,8p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

control_dir=${TMPDIR:-/tmp}/xcloud-ssh-$(id -u)
mkdir -p "$control_dir"
chmod 700 "$control_dir" 2>/dev/null || true
ssh_opts=(-o ControlMaster=auto -o "ControlPath=$control_dir/%C" -o ControlPersist=60
          -o ServerAliveInterval=2 -o ServerAliveCountMax=3)
[[ -n $key ]] && ssh_opts+=(-i "$key" -o IdentitiesOnly=yes)
preview_id=io.github.batjeciftci.openxcloud.preview

run_once() {
    local build_args=(--preview)
    if [[ -n $version ]]; then build_args+=("$version"); fi
    echo "== [$(date +%H:%M:%S)] preview ${version:-next version}"
    release/scripts/build-webos.sh "${build_args[@]}"
    local ipk
    ipk=$(ls -t dist/${preview_id}_*_arm.ipk 2>/dev/null | head -n 1 || true)
    [[ -n $ipk && -f $ipk ]] || { echo "Missing preview IPK under dist/${preview_id}_*_arm.ipk" >&2; return 1; }
    local label=${ipk##*/}
    label=${label#${preview_id}_}
    label=${label%_arm.ipk}
    echo "== preview $label ($ipk)"
    if (( install )); then
        TV_HOST=$host TV_KEY=$key release/scripts/tv-install.sh "$ipk"
    else
        echo "Skipping install (--no-install): $ipk"
        return 0
    fi
    if (( launch )); then
        ssh "${ssh_opts[@]}" "$host" \
            "luna-send -n 1 -f luna://com.webos.applicationManager/launch '{\"id\":\"$preview_id\"}'" \
            >/dev/null 2>&1 || echo "Launch request did not return success" >&2
    fi
    if (( logs )); then
        echo "== Recent app log"
        ssh "${ssh_opts[@]}" "$host" "tail -n 80 /tmp/xcloud-native.log 2>/dev/null || true"
    fi
    echo "== [$(date +%H:%M:%S)] preview $label ready"
}

if (( watch == 0 )); then
    run_once
    exit 0
fi

stamp="$repo/build/.dev-preview-stamp"
mkdir -p "$repo/build"
echo "Watching packages/, platforms/webos/, release/, CMakeLists.txt (Ctrl-C to stop)"
while true; do
    touch "$stamp"
    run_once || true
    while true; do
        changed=$(find packages platforms/webos release -type f -newer "$stamp" -print -quit 2>/dev/null || true)
        [[ -z $changed && -f CMakeLists.txt && CMakeLists.txt -nt $stamp ]] && changed=CMakeLists.txt
        [[ -n $changed ]] && break
        sleep 1
    done
    echo "== Change detected: $changed"
done
