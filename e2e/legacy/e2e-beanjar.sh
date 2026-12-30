#!/bin/bash
# One-command deterministic E2E harness for the preview app in the Beanjar TV container.
# Artifacts stay under git-ignored .local/e2e/<run>/; XC_TV_STATE (tokens/settings/VM) is never reset.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
here="$root"
legacy_dir="$root/e2e/legacy"
invoke_dir=$PWD
preview_id=io.github.batjeciftci.openxcloud.preview
app_dir=/media/developer/apps/usr/palm/applications/$preview_id
conf_dir=$app_dir/conf
debug_marker=$conf_dir/debug
guest_socket=$conf_dir/diagnostics.sock
scenario_dir="$legacy_dir/diagnostics/scenarios"
export XC_TV_STATE=${XC_TV_STATE:-$root/.local/beanjar}
podman_bin=${XC_E2E_PODMAN:-podman}

command=run
fast=0
keep_vm=1
keep_debug=0
do_build=0
do_install=1
ipk=""
all_scenarios=0
smoke=0
include_live=0
ready_timeout=45
run_name=""
scenario_args=()
marker_created=0
relay_pid=""
run_dir=""
run_ipk=""
host_sock=""
host_tmp=""
screenshots_mode=auto
selected_ipk=""

die() { echo "e2e-beanjar: $*" >&2; exit 1; }
log() { echo "== $*"; }

usage() {
    cat <<'EOF'
Usage: tools/e2e-beanjar.sh [COMMAND] [OPTIONS]

Deterministic E2E harness for the preview app in the Beanjar TV container.

Commands (default: run):
  run             Warm VM/app as needed, ensure debug bridge, run scenarios, collect artifacts, clean up
  up              Warm the Podman TV container and boot Beanjar tv1 (tools/containers.sh tv up)
  build           Cross-build the preview IPK (tools/build-webos.sh --preview)
  install         Install --ipk or the newest dist preview IPK (use --build to build first)
  enable-debug    Safely create the preview app's conf/debug marker (never creates conf/)
  disable-debug   Remove the preview app's conf/debug marker (never removes conf/)
  launch          Close and relaunch the preview app, wait for its guest diagnostics socket
  status          Print container, VM, app, debug marker and guest socket readiness
  down            Stop and remove the TV container (VM state under XC_TV_STATE is preserved)
  smoke           Shortcut for run --smoke --fast (assertion-only app-sweep; add --screenshots for full)

Options:
  --fast              Reuse running VM and installed app; skip VM boot, IPK build and install
  --scenario FILE     Scenario JSON path or file name under tools/diagnostics/scenarios (repeatable)
  --all               Run every deterministic scenario (skips scenarios marked "live": true)
  --smoke             Run the fast read-only app-sweep scenario (implies --fast/assertion-only)
  --include-live      With --all, also run scenarios marked "live": true (external services)
  --ipk PATH          Preview IPK under native-app/dist to install
  --build             Build the preview IPK before installing
  --no-install        Skip installing an IPK even when not --fast
  --screenshots       Capture checkpoint/screenshot images (default for warm/cold runs)
  --no-screenshots    Assertion-only mode without screenshot capture (default for --fast)
  --assert-only       Alias for --no-screenshots
  --keep-debug        Leave a conf/debug marker created by this run in place
  --keep-vm           Leave the TV container running (default)
  --stop-vm           Stop and remove the TV container after a run
  --ready-timeout N   Seconds to wait for the diagnostics socket/bridge (default 45)
  --run-name NAME     Artifact directory name under .local/e2e/ (default UTC timestamp)
  -h, --help          Show this help

Artifacts are written under .local/e2e/<run>/ (git-ignored). The harness never resets
XC_TV_STATE or tokens/settings and never creates the preview app's conf/ directory.
EOF
}

while (($#)); do
    case "$1" in
        --fast) fast=1; shift ;;
        --keep-vm) keep_vm=1; shift ;;
        --stop-vm) keep_vm=0; shift ;;
        --screenshots) screenshots_mode=on; shift ;;
        --no-screenshots|--assert-only) screenshots_mode=off; shift ;;
        --keep-debug) keep_debug=1; shift ;;
        --ipk) (($# >= 2)) || die "--ipk needs a path"; ipk=$2; shift 2 ;;
        --build) do_build=1; shift ;;
        --no-install) do_install=0; shift ;;
        --scenario) (($# >= 2)) || die "--scenario needs a path"; scenario_args+=("$2"); shift 2 ;;
        --all) all_scenarios=1; shift ;;
        --smoke) smoke=1; shift ;;
        --include-live) include_live=1; shift ;;
        --ready-timeout) (($# >= 2)) || die "--ready-timeout needs seconds"; ready_timeout=$2; shift 2 ;;
        --run-name) (($# >= 2)) || die "--run-name needs a name"; run_name=$2; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        run|up|build|install|enable-debug|disable-debug|launch|status|down|smoke) command=$1; shift ;;
        --) shift; while (($#)); do scenario_args+=("$1"); shift; done ;;
        -*) die "unknown option: $1 (try --help)" ;;
        *) scenario_args+=("$1"); shift ;;
    esac
done
if [[ $command == smoke ]]; then
    command=run
    smoke=1
fi
if (( smoke )); then
    fast=1
fi
[[ $ready_timeout =~ ^[0-9]+$ ]] && (( ready_timeout > 0 )) || die "--ready-timeout must be a positive integer"
if [[ $command != run ]] && ((${#scenario_args[@]} > 0)); then
    if [[ $command != up || ${#scenario_args[@]} != 1 ]]; then
        die "scenario arguments are only valid with run (command: $command)"
    fi
fi
if (( fast && do_build )); then
    die "--fast skips builds; omit --build or drop --fast"
fi

tv_name=$("$here/ci/scripts/containers.sh" tv name)

container_running() {
    "$podman_bin" inspect -f '{{.State.Running}}' "$tv_name" 2>/dev/null | grep -qx true
}

vm_ready() {
    container_running || return 1
    "$podman_bin" exec "$tv_name" beanjar shell tv1 -- sh -c 'exit 0' >/dev/null 2>&1
}

require_vm() {
    container_running || die "TV container $tv_name is not running; run: $here/tools/containers.sh tv up"
    vm_ready || die "Beanjar VM tv1 is not responding in container $tv_name"
}

ensure_vm() {
    if (( fast )); then
        require_vm
        return
    fi
    if ! container_running || ! vm_ready; then
        log "ensuring Beanjar TV container/VM (state: $XC_TV_STATE)"
        "$here/ci/scripts/containers.sh" tv up
    fi
    require_vm
}

guest_sh() {
    "$podman_bin" exec "$tv_name" beanjar shell tv1 -- "$@"
}

guest_python_ok() {
    guest_sh sh -c 'command -v python3 >/dev/null 2>&1 || command -v python2.7 >/dev/null 2>&1 || command -v python2 >/dev/null 2>&1 || command -v python >/dev/null 2>&1' >/dev/null 2>&1
}

require_guest_python() {
    guest_python_ok || die "no guest python interpreter found in Beanjar tv1; the persistent diagnostics relay needs python3 or python2.7 inside the guest (check: beanjar shell tv1 -- python2.7 --version)"
}

app_installed() {
    guest_sh sh -c "[ -d '$app_dir' ]" >/dev/null 2>&1
}

conf_exists() {
    guest_sh sh -c "[ -d '$conf_dir' ]" >/dev/null 2>&1
}

enable_debug_marker() {
    require_vm
    local out
    if ! out=$(guest_sh sh -c "conf='$conf_dir'; [ -d \"\$conf\" ] || { echo 'conf directory missing' >&2; exit 3; }; if [ -e \"\$conf/debug\" ]; then echo present; else ( umask 022; : > \"\$conf/debug\" ) || exit 4; echo created; fi" 2>&1); then
        die "cannot enable debug marker: $out"
    fi
    out=${out##*$'\n'}
    case "$out" in
        created) echo created ;;
        present) echo present ;;
        *) die "unexpected guest response enabling debug marker: $out" ;;
    esac
}

disable_debug_marker() {
    require_vm
    local out
    if ! out=$(guest_sh sh -c "conf='$conf_dir'; [ -d \"\$conf\" ] || exit 0; if [ -e \"\$conf/debug\" ]; then rm -f \"\$conf/debug\" && echo removed; else echo absent; fi" 2>&1); then
        die "cannot remove debug marker: $out"
    fi
    out=${out##*$'\n'}
    case "$out" in
        removed) echo removed ;;
        absent) echo absent ;;
        *) die "unexpected guest response removing debug marker: $out" ;;
    esac
}

remove_debug_marker_quiet() {
    guest_sh sh -c "rm -f '$debug_marker'" >/dev/null 2>&1 || true
}

pick_ipk() {
    local candidate=""
    if [[ -n $ipk ]]; then
        candidate=$ipk
        [[ $candidate == /* ]] || candidate="$invoke_dir/$candidate"
        [[ -f $candidate ]] || { echo "IPK not found: $candidate" >&2; return 1; }
    else
        candidate=$(ls -t "$here"/dist/${preview_id}_*_arm.ipk 2>/dev/null | head -n1 || true)
        [[ -n $candidate ]] || return 1
    fi
    candidate=$(readlink -f "$candidate")
    if [[ $candidate != "$here/dist/"* ]]; then
        echo "IPK must be under $here/dist (mounted as /ipk in the TV container)" >&2
        return 1
    fi
    printf '%s\n' "$candidate"
}

build_preview_ipk() {
    log "building preview IPK"
    (cd "$here" && ./release/scripts/build-webos.sh --preview)
}

select_preview_ipk() {
    local path
    if ! path=$(pick_ipk); then
        die "no preview IPK under $here/dist/${preview_id}_*_arm.ipk; run with --build or tools/build-webos.sh --preview"
    fi
    local verified
    if ! verified=$("$legacy_dir/e2e_beanjar.py" verify-ipk "$path" 2>&1); then
        die "refusing to install IPK that is not a valid OpenXCloud Preview package: $verified"
    fi
    selected_ipk=$path
}

install_selected_ipk() {
    local path=$1
    log "installing $(basename "$path")"
    "$podman_bin" exec "$tv_name" beanjar ares-install -d tv1 "/ipk/${path##*/}"
    run_ipk=$path
}


close_preview_app() {
    guest_sh sh -c "luna-send -n 1 luna://com.webos.applicationManager/closeByAppId '{\"id\":\"$preview_id\"}' >/dev/null 2>&1 || true" || true
}

launch_preview_app() {
    require_vm
    close_preview_app
    "$podman_bin" exec "$tv_name" beanjar ares-launch -d tv1 "$preview_id"
}

wait_guest_socket() {
    local deadline=$((SECONDS + ready_timeout))
    while (( SECONDS < deadline )); do
        if guest_sh sh -c "[ -S '$guest_socket' ]" >/dev/null 2>&1; then
            return 0
        fi
        sleep 0.5
    done
    return 1
}

cleanup() {
    local rc=$?
    trap - EXIT INT TERM
    if [[ -n $relay_pid ]]; then
        kill "$relay_pid" 2>/dev/null || true
        wait "$relay_pid" 2>/dev/null || true
        relay_pid=""
    fi
    if [[ $command == run && $marker_created == 1 && $keep_debug == 0 ]]; then
        remove_debug_marker_quiet || true
    fi
    if [[ $command == run && $keep_vm == 0 ]]; then
        "$here/ci/scripts/containers.sh" tv down >/dev/null 2>&1 || true
    fi
    if [[ -n $run_dir ]]; then
        rm -f "$run_dir/relay.pid" "$run_dir/diagnostics.sock"
    fi
    if [[ -n $host_sock ]]; then
        rm -f "$host_sock"
    fi
    if [[ -n $host_tmp ]]; then
        rm -rf "$host_tmp"
    fi
    exit "$rc"
}

scenario_is_live() {
    python3 -c 'import json, sys
try:
    data = json.load(open(sys.argv[1], encoding="utf-8"))
except Exception:
    data = {}
raise SystemExit(0 if data.get("live") else 1)' "$1"
}

scenario_name() {
    python3 - "$1" <<'PY'
import json
import re
import sys
from pathlib import Path
path = Path(sys.argv[1])
try:
    data = json.loads(path.read_text(encoding="utf-8"))
except Exception:
    data = {}
name = data.get("name") or path.stem
clean = re.sub(r"[^A-Za-z0-9._-]+", "-", str(name)).strip(".-")
print(clean or path.stem)
PY
}

resolve_scenario_path() {
    local arg=$1
    if [[ -f $arg ]]; then readlink -f "$arg"; return 0; fi
    if [[ -f "$invoke_dir/$arg" ]]; then readlink -f "$invoke_dir/$arg"; return 0; fi
    if [[ -f "$scenario_dir/$arg" ]]; then readlink -f "$scenario_dir/$arg"; return 0; fi
    if [[ -f "$scenario_dir/$arg.json" ]]; then readlink -f "$scenario_dir/$arg.json"; return 0; fi
    return 1
}

start_relay() {
    local sock=$host_sock
    rm -f "$sock"
    "$legacy_dir/e2e_beanjar.py" relay --podman "$podman_bin" --container "$tv_name" \
        --socket "$sock" --guest-socket "$guest_socket" >"$run_dir/relay.out" 2>&1 &
    relay_pid=$!
    printf '%s\n' "$relay_pid" >"$run_dir/relay.pid"
    local deadline=$((SECONDS + 10))
    while (( SECONDS < deadline )); do
        if [[ -S $sock ]]; then
            return 0
        fi
        if ! kill -0 "$relay_pid" 2>/dev/null; then
            wait "$relay_pid" 2>/dev/null || true
            relay_pid=""
            die "relay exited before creating $sock (see $run_dir/relay.out)"
        fi
        sleep 0.1
    done
    die "relay did not create $sock (see $run_dir/relay.out)"
}

bridge_ping() {
    timeout 10 "$legacy_dir/xc-diag" --socket "$host_sock" ping >/dev/null 2>&1
}

wait_bridge() {
    local deadline=$((SECONDS + ready_timeout))
    while (( SECONDS < deadline )); do
        if bridge_ping; then
            return 0
        fi
        kill -0 "$relay_pid" 2>/dev/null || return 1
        sleep 0.25
    done
    return 1
}

collect_outputs() {
    local sock=$host_sock capture_screenshots=$1
    "$legacy_dir/xc-diag" --socket "$sock" state --out "$run_dir/final-state.json" >/dev/null 2>&1 \
        || log "warning: final state capture failed"
    "$legacy_dir/xc-diag" --socket "$sock" logs --since 0 --limit 200 --out "$run_dir/final-logs.json" >/dev/null 2>&1 \
        || log "warning: final logs capture failed"
    if (( capture_screenshots )); then
        "$legacy_dir/xc-diag" --socket "$sock" screenshot --mode ui --out "$run_dir/final-screenshot.png" >/dev/null 2>&1 \
            || log "warning: final screenshot capture failed"
    fi
}

write_run_json() {
    local status=$1
    shift
    python3 - "$run_dir/run.json" "$status" "$tv_name" "$run_ipk" "$fast" "$started_at" "$finished_at" "$@" <<'PY'
import json
import sys
out, status, container, ipk, fast, started, finished, *results = sys.argv[1:]
scenarios = []
for item in results:
    name, rc = item.rsplit("=", 1)
    scenarios.append({"name": name, "returncode": int(rc), "ok": int(rc) == 0})
data = {
    "ok": status == "ok",
    "container": container,
    "ipk": ipk or None,
    "fast": fast == "1",
    "started": started,
    "finished": finished,
    "scenarios": scenarios,
}
with open(out, "w", encoding="utf-8") as handle:
    json.dump(data, handle, indent=2, sort_keys=True)
    handle.write("\n")
PY
}

run_harness() {
    run_name=${run_name:-$(date -u +%Y%m%d-%H%M%S)}
    [[ $run_name =~ ^[A-Za-z0-9._-]+$ && $run_name != .* ]] || die "invalid --run-name: $run_name"
    run_dir="$root/.local/e2e/$run_name"
    if [[ -e $run_dir ]]; then
        run_dir="${run_dir}-$$"
    fi
    mkdir -p "$run_dir/scenarios"
    started_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    trap cleanup EXIT
    trap 'exit 130' INT TERM
    host_tmp=$(mktemp -d "${TMPDIR:-/tmp}/xc-e2e.XXXXXX")
    chmod 700 "$host_tmp"
    host_sock="$host_tmp/diag.sock"

    if (( ${#scenario_args[@]} == 0 && all_scenarios == 0 && smoke == 0 )); then
        all_scenarios=1
    fi
    if (( smoke && ${#scenario_args[@]} == 0 && all_scenarios == 0 )); then
        scenario_args=("app-sweep.json")
    fi
    local scenario_files=()
    local arg path
    for arg in "${scenario_args[@]}"; do
        path=$(resolve_scenario_path "$arg") || die "scenario not found: $arg"
        scenario_files+=("$path")
    done
    if (( all_scenarios )); then
        while IFS= read -r path; do
            [[ -f $path ]] || continue
            if (( ! include_live )) && scenario_is_live "$path"; then
                log "skipping live scenario $(basename "$path")"
                continue
            fi
            scenario_files+=("$path")
        done < <(printf '%s\n' "$scenario_dir"/*.json | sort)
    fi
    ((${#scenario_files[@]} > 0)) || die "no scenarios selected"
    for path in "${scenario_files[@]}"; do
        "$legacy_dir/xc-diag" scenario --validate "$path" >/dev/null
    done

    local planned_install=0
    if (( ! fast )); then
        if (( do_build )); then
            build_preview_ipk
        fi
        if (( do_install )); then
            if [[ -n $ipk ]] || pick_ipk >/dev/null 2>&1; then
                select_preview_ipk
                planned_install=1
            fi
        fi
    fi
    ensure_vm
    if (( ! fast )) && (( do_install )); then
        if (( planned_install )); then
            install_selected_ipk "$selected_ipk"
        elif app_installed; then
            log "no preview IPK under dist; reusing installed preview app"
        else
            die "preview app is not installed and no preview IPK exists under $here/dist; run with --build or tools/build-webos.sh --preview"
        fi
    fi
    require_vm
    app_installed || die "preview app is not installed at $app_dir"
    conf_exists || die "preview app conf/ directory is missing at $conf_dir; reinstall the preview IPK (never mkdir conf)"
    require_guest_python

    start_relay
    local installed_here=0
    if [[ -n $run_ipk ]]; then
        installed_here=1
    fi
    local marker_result
    if ! bridge_ping; then
        marker_result=$(enable_debug_marker) || exit $?
        if [[ $marker_result == created ]]; then
            marker_created=1
            log "enabled preview conf/debug"
        else
            log "preview conf/debug already present"
        fi
        log "launching preview app"
        launch_preview_app
        if ! wait_bridge; then
            echo "--- relay log ---" >&2
            tail -n 30 "$run_dir/relay.out" >&2 || true
            die "diagnostics bridge did not become ready within ${ready_timeout}s"
        fi
    elif (( installed_here )); then
        marker_result=$(enable_debug_marker) || exit $?
        if [[ $marker_result == created ]]; then
            marker_created=1
        fi
        log "relaunching preview app after install"
        launch_preview_app
        if ! wait_bridge; then
            echo "--- relay log ---" >&2
            tail -n 30 "$run_dir/relay.out" >&2 || true
            die "diagnostics bridge did not become ready within ${ready_timeout}s"
        fi
    else
        log "diagnostics bridge already ready; skipping launch"
    fi

    local scenario_screenshots=1
    case "$screenshots_mode" in
        on) scenario_screenshots=1 ;;
        off) scenario_screenshots=0 ;;
        auto) if (( fast )); then scenario_screenshots=0; fi ;;
    esac
    local scenario_shot_flag=--screenshots
    if (( scenario_screenshots == 0 )); then
        scenario_shot_flag=--no-screenshots
    fi
    local failed=0
    local scenario_results=()
    local name out rc
    local -A seen_names=()
    for path in "${scenario_files[@]}"; do
        name=$(scenario_name "$path")
        if [[ -n ${seen_names[$name]:-} ]]; then
            die "duplicate scenario name: $name"
        fi
        seen_names[$name]=1
        out="$run_dir/scenarios/$name"
        log "scenario $name ($path)"
        set +e
        "$legacy_dir/xc-diag" --socket "$host_sock" scenario "$path" \
            --out-dir "$out" "$scenario_shot_flag" >"$run_dir/scenarios/$name.log" 2>&1
        rc=$?
        set -e
        if (( rc == 0 )); then
            log "PASS $name"
        else
            log "FAIL $name (exit $rc; see $run_dir/scenarios/$name.log and $out/error.json)"
            failed=1
            "$legacy_dir/xc-diag" --socket "$host_sock" resume >/dev/null 2>&1 || true
        fi
        scenario_results+=("$name=$rc")
    done

    collect_outputs "$scenario_screenshots"
    finished_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    if (( failed )); then
        write_run_json failed "${scenario_results[@]}"
        echo "run artifacts: $run_dir" >&2
        echo "E2E result: FAIL ${#scenario_results[@]} scenario(s)" >&2
        exit 1
    fi
    write_run_json ok "${scenario_results[@]}"
    echo "run artifacts: $run_dir"
    echo "E2E result: PASS ${#scenario_results[@]} scenario(s)"
}

case "$command" in
    run)
        run_harness
        ;;
    up)
        if ((${#scenario_args[@]} > 0)); then
            "$here/ci/scripts/containers.sh" tv up "${scenario_args[0]}"
        else
            "$here/ci/scripts/containers.sh" tv up
        fi
        ;;
    build)
        build_preview_ipk
        ;;
    install)
        if (( do_build )); then
            build_preview_ipk
        fi
        select_preview_ipk
        ensure_vm
        install_selected_ipk "$selected_ipk"
        echo "installed: $run_ipk"
        ;;
    enable-debug)
        ensure_vm
        app_installed || die "preview app is not installed at $app_dir"
        conf_exists || die "preview app conf/ directory is missing at $conf_dir; never mkdir conf"
        result=$(enable_debug_marker)
        case "$result" in
            created) echo "debug marker created: $debug_marker" ;;
            present) echo "debug marker already present: $debug_marker" ;;
        esac
        ;;
    disable-debug)
        ensure_vm
        result=$(disable_debug_marker)
        case "$result" in
            removed) echo "debug marker removed: $debug_marker" ;;
            absent) echo "debug marker absent: $debug_marker" ;;
        esac
        ;;
    launch)
        ensure_vm
        app_installed || die "preview app is not installed at $app_dir"
        guest_sh sh -c "[ -e '$debug_marker' ]" >/dev/null 2>&1 \
            || die "preview debug marker is absent; run enable-debug first"
        launch_preview_app
        if wait_guest_socket; then
            echo "preview launched; diagnostics socket ready: $guest_socket"
        else
            die "preview launched but diagnostics socket did not appear within ${ready_timeout}s"
        fi
        ;;
    status)
        running=no
        vm=no
        if container_running; then
            running=yes
            if vm_ready; then
                vm=yes
            fi
        fi
        app=no
        conf=no
        debug=absent
        sock=no
        python=none
        if [[ $vm == yes ]]; then
            info=$(guest_sh sh -c "a=no; [ -d '$app_dir' ] && a=yes; c=no; [ -d '$conf_dir' ] && c=yes; d=absent; [ -e '$debug_marker' ] && d=present; s=no; [ -S '$guest_socket' ] && s=yes; p=none; for x in python3 python2.7 python2 python; do if command -v \"\$x\" >/dev/null 2>&1; then p=\"\$x\"; break; fi; done; echo \"app=\$a conf=\$c debug=\$d socket=\$s python=\$p\"" 2>/dev/null || echo "app=no conf=no debug=absent socket=no python=none")
            app=$(printf '%s\n' "$info" | sed -n 's/.*app=\([a-z]*\).*/\1/p')
            conf=$(printf '%s\n' "$info" | sed -n 's/.*conf=\([a-z]*\).*/\1/p')
            debug=$(printf '%s\n' "$info" | sed -n 's/.*debug=\([a-z]*\).*/\1/p')
            sock=$(printf '%s\n' "$info" | sed -n 's/.*socket=\([a-z]*\).*/\1/p')
            python=$(printf '%s\n' "$info" | sed -n 's/.*python=\([A-Za-z0-9._-]*\).*/\1/p')
        fi
        echo "container=$tv_name"
        echo "running=$running"
        echo "vm_ready=$vm"
        echo "state=$XC_TV_STATE"
        echo "app_id=$preview_id"
        echo "app_dir=$app_dir"
        echo "app_installed=$app"
        echo "conf_dir_exists=$conf"
        echo "debug_marker=$debug"
        echo "guest_socket=$sock"
        echo "guest_python=$python"
        ;;
    down)
        "$here/ci/scripts/containers.sh" tv down
        ;;
    *)
        die "unknown command: $command"
        ;;
esac
