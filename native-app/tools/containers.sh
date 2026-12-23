#!/bin/bash
# Warm, reusable Podman workbench for host checks/builds and the Beanjar TV VM.
# The TV VM library (including sign-in and installed apps) persists in .local/beanjar;
# the containers themselves stay open during a dev session and are removed by `down`.
# Usage:
#   tools/containers.sh host up|down|run CMD...
#   tools/containers.sh tv up [FIRMWARE]|down|reset|preview [IPK]|screenshot [FILE]|run CMD...
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$here/.." && pwd)
tag=$(printf %s "$here" | cksum); tag=${tag%% *}
host_name=xc-host-$tag
tv_name=xc-tv-$tag
host_image=xc-host:latest
tv_image=xc-tv:latest
tv_state=${XC_TV_STATE:-$root/.local/beanjar}

die() { echo "containers: $*" >&2; exit 1; }
usage() {
    echo "usage: tools/containers.sh host up|down|run CMD..." >&2
    echo "       tools/containers.sh tv up [FIRMWARE]|down|reset|name|preview [IPK]|screenshot [FILE]|run CMD..." >&2
    exit 2
}
running() { podman inspect -f '{{.State.Running}}' "$1" 2>/dev/null | grep -qx true; }
drop() { podman rm -f "$1" >/dev/null 2>&1 || true; }
build_image() {
    podman build -q -t "$2" -f "$here/tools/containers/$1" "$here/tools/containers" >/dev/null
}

host_up() {
    if running "$host_name"; then return; fi
    drop "$host_name"
    build_image host.Containerfile "$host_image"
    local args=(-d --name "$host_name" -v "$root:$root" -w "$here" -e HOME=/tmp)
    local tp tc
    tp=$(readlink -f "$here/third_party" 2>/dev/null || true)
    [[ -n $tp && $tp != "$here/third_party" ]] && args+=(-v "$tp:$tp")
    tc=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}
    [[ -d $tc ]] && args+=(-v "$tc:$tc:ro" -e WEBOS_TOOLCHAIN="$tc")
    podman run "${args[@]}" "$host_image" >/dev/null
    echo "host container ready: $host_name"
}

tv_vm_state() {
    local out
    out=$(podman exec "$tv_name" beanjar show tv1 --json 2>/dev/null || true)
    [[ -n $out ]] || return 0
    python3 -c 'import json, sys; d = json.load(sys.stdin); print(str(d.get("state", "")).strip().lower() if isinstance(d, dict) else "")' <<<"$out" 2>/dev/null || true
}

tv_wait_ready() {
    local slept=0 limit=${XC_TV_BOOT_TIMEOUT:-600}
    while ! podman exec "$tv_name" beanjar ares-shell -d tv1 -r true >/dev/null 2>&1; do
        slept=$((slept + 2))
        ((slept < limit)) || die "tv1 not ready after ${limit}s; check: tools/containers.sh tv run -- beanjar log show tv1 logs/webos.log"
        sleep 2
    done
}

tv_up() {
    if running "$tv_name"; then
        local state
        state=$(tv_vm_state)
        if [[ $state == running ]] && podman exec "$tv_name" beanjar ares-shell -d tv1 -r true >/dev/null 2>&1; then
            return
        fi
        if [[ $state == stopping ]]; then
            local slept=0 limit=${XC_TV_BOOT_TIMEOUT:-600}
            while [[ $(tv_vm_state) == stopping ]]; do
                slept=$((slept + 2))
                ((slept < limit)) || die "tv1 still stopping after ${limit}s"
                sleep 2
            done
            state=$(tv_vm_state)
        fi
        if [[ $state == off || -z $state ]]; then
            podman exec "$tv_name" beanjar start tv1
        fi
        tv_wait_ready
        podman exec "$tv_name" beanjar vnc start tv1 >/dev/null 2>&1 || true
        echo "tv container ready: $tv_name (beanjar tv1, state $tv_state)"
        return
    fi
    local fw=${1:-${XC_FIRMWARE:-}}
    local fresh=1
    [[ -d $tv_state/vms/tv1 ]] && fresh=0
    if ((fresh)); then
        [[ -n $fw ]] || die "tv up needs a firmware .epk or extracted paks directory (or XC_FIRMWARE) for a new VM"
        [[ -e $fw ]] || die "firmware not found: $fw"
        fw=$(readlink -f "$fw")
    fi
    drop "$tv_name"
    build_image tv.Containerfile "$tv_image"
    mkdir -p "$here/dist" "$tv_state"
    # bwrap cannot mount /proc in this rootless container, so the media helper needs --no-sandbox
    # for NDL video to reach Beanjar's software decoder and capture.
    local args=(-d --name "$tv_name" -e "MEDIA_SANDBOX=${XC_MEDIA_SANDBOX:-off}"
        -v "$tv_state:/root/.local/share/beanjar" -v "$here/dist:/ipk:ro")
    [[ -d /dev/dri ]] && args+=(--device /dev/dri)
    local link=${XC_TV_LINK:-nat}
    if [[ $link == nat && -e /dev/net/tun ]]; then
        args+=(--device /dev/net/tun --cap-add NET_ADMIN --security-opt unmask=/proc/sys)
    elif [[ $link == nat ]]; then
        link=off
    fi
    ((fresh)) && args+=(-v "$fw:/firmware:ro")
    podman run "${args[@]}" "$tv_image" >/dev/null
    if ((fresh)); then
        local create=(beanjar create tv1 --firmware /firmware --layers normal,gl,devmode --link "$link" --mode direct)
        [[ -d $fw ]] && create+=(--import)
        podman exec "$tv_name" "${create[@]}"
    fi
    # A NAT VM needs LAN access for console discovery and Remote Play ICE.
    podman exec "$tv_name" beanjar config set tv1 lan_access=on >/dev/null
    podman exec "$tv_name" beanjar start tv1
    tv_wait_ready
    podman exec "$tv_name" beanjar vnc start tv1 >/dev/null
    echo "tv container ready: $tv_name (beanjar tv1, state $tv_state)"
}

tv_stop() {
    if running "$tv_name"; then podman exec "$tv_name" beanjar stop tv1 >/dev/null 2>&1 || true; fi
}

tv_preview() {
    running "$tv_name" || die "tv container is not running; run 'tools/containers.sh tv up' first"
    local ipk=${1:-}
    if [[ -z $ipk ]]; then
        ipk=$(ls -t "$here"/dist/io.github.batjeciftci.openxcloud.preview_*_arm.ipk 2>/dev/null | head -n1 || true)
    fi
    [[ -n $ipk && -f $ipk ]] || die "no preview IPK; build with tools/build-webos.sh --preview"
    ipk=$(readlink -f "$ipk")
    [[ $ipk == "$here/dist/"* ]] || die "IPK must be under $here/dist"
    podman exec "$tv_name" beanjar ares-install -d tv1 "/ipk/${ipk##*/}"
    podman exec "$tv_name" beanjar ares-launch -d tv1 io.github.batjeciftci.openxcloud.preview
}

tv_screenshot() {
    running "$tv_name" || die "tv container is not running"
    local out=${1:-$root/.local/tv-screenshot-$(date +%Y%m%d-%H%M%S).png}
    mkdir -p "$(dirname "$out")"
    podman exec "$tv_name" beanjar screenshot tv1 - > "$out"
    echo "$out"
}

[[ $# -ge 2 ]] || usage
service=$1 action=$2; shift 2
if [[ ${1:-} == -- ]]; then shift; fi
case "$service:$action" in
    host:up) host_up ;;
    host:down) drop "$host_name" ;;
    host:run)
        if ! running "$host_name"; then host_up; fi
        [[ $# -gt 0 ]] || usage
        podman exec -w "$here" "$host_name" "$@" ;;
    tv:up) tv_up "$@" ;;
    tv:down) tv_stop; drop "$tv_name" ;;
    tv:reset) tv_stop; drop "$tv_name"; rm -rf "$tv_state" ;;
    tv:name) echo "$tv_name" ;;
    tv:preview) tv_preview "$@" ;;
    tv:screenshot) tv_screenshot "$@" ;;
    tv:run)
        running "$tv_name" || die "tv container is not running; run 'tools/containers.sh tv up' first"
        [[ $# -gt 0 ]] || usage
        podman exec "$tv_name" "$@" ;;
    *) usage ;;
esac
