#!/usr/bin/env python3
"""Host-side tests for the Beanjar E2E relay and harness argument handling.

Uses a mock diagnostics Unix socket and a stub `podman` executable that runs the guest
relay command locally; no VM or container is touched.
"""
import gzip
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
NATIVE_APP = HERE.parent
REPO_ROOT = NATIVE_APP.parent
CLI = NATIVE_APP / "tools" / "xc-diag"
HELPER = NATIVE_APP / "tools" / "e2e_beanjar.py"
HARNESS = NATIVE_APP / "tools" / "e2e-beanjar.sh"

sys.path.insert(0, str(HERE))
from test_diagnostics_cli import MockBridge  # noqa: E402


def run_cli(socket_path, *args, timeout=15):
    return subprocess.run(
        [sys.executable, str(CLI), "--socket", str(socket_path), *args],
        cwd=str(NATIVE_APP),
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def wait_for_socket(path, proc, timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists():
            return True
        if proc.poll() is not None:
            return False
        time.sleep(0.02)
    return False


def process_alive(pid):
    return Path(f"/proc/{pid}").exists()


def make_ipk(path, app_id, title, version="0.3.2", appinfo_value=None, packageinfo_value=None,
             extra_members=None, extra_links=None):
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode="w") as tar:
        def add_file(name, content):
            info = tarfile.TarInfo(name)
            info.size = len(content)
            info.mode = 0o644
            tar.addfile(info, io.BytesIO(content))

        if appinfo_value is None:
            appinfo_value = {"id": app_id, "title": title, "version": version}
        if packageinfo_value is None:
            packageinfo_value = {"id": app_id, "app": app_id, "loc_name": title, "version": version}
        if not isinstance(appinfo_value, bytes):
            appinfo_value = json.dumps(appinfo_value).encode("utf-8")
        if not isinstance(packageinfo_value, bytes):
            packageinfo_value = json.dumps(packageinfo_value).encode("utf-8")
        add_file(f"usr/palm/applications/{app_id}/appinfo.json", appinfo_value)
        add_file(f"usr/palm/packages/{app_id}/packageinfo.json", packageinfo_value)
        conf = tarfile.TarInfo(f"usr/palm/applications/{app_id}/conf")
        conf.type = tarfile.DIRTYPE
        conf.mode = 0o1770
        tar.addfile(conf)
        for extra in extra_members or []:
            add_file(extra, b"unexpected")
        for kind, name, target in extra_links or []:
            info = tarfile.TarInfo(name)
            info.type = tarfile.SYMTYPE if kind == "sym" else tarfile.LNKTYPE
            info.linkname = target
            tar.addfile(info)
    data_tar = gzip.compress(data.getvalue())
    control = io.BytesIO()
    with tarfile.open(fileobj=control, mode="w") as tar:
        content = f"Package: {app_id}\nVersion: {version}\nDescription: {title}\n".encode("utf-8")
        info = tarfile.TarInfo("control")
        info.size = len(content)
        info.mode = 0o644
        tar.addfile(info, io.BytesIO(content))
    control_tar = gzip.compress(control.getvalue())

    def ar_member(name, payload):
        header = f"{name:<16}{0:<12}{0:<6}{0:<6}{'100644':<8}{len(payload):<10}`\n".encode("ascii")
        assert len(header) == 60
        return header + payload + (b"\n" if len(payload) % 2 else b"")

    path.write_bytes(
        b"!<arch>\n"
        + ar_member("debian-binary", b"2.0\n")
        + ar_member("control.tar.gz", control_tar)
        + ar_member("data.tar.gz", data_tar)
    )


def main():
    checks = 0

    def check(cond, message):
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError(message)

    state = {"screen": "home", "modal": "none", "idle": True, "input": {"pending_virtual": 0}, "stream": {"active": False}}
    logs = [
        {"seq": 1, "time": "t1", "level": "info", "tag": "diag", "message": "relay test ready"},
        {"seq": 2, "time": "t2", "level": "warn", "tag": "ui", "message": "slow frame"},
    ]
    bridge = MockBridge(state, logs)
    tmpdir = Path(tempfile.mkdtemp(prefix="xc-e2e-beanjar-"))
    relay = None
    relay2 = None
    relay3 = None
    out_dir = REPO_ROOT / ".local" / "diagnostics" / ("e2e-relay-test-" + str(os.getpid()))
    try:
        fake_podman = tmpdir / "podman"
        call_log = tmpdir / "podman-calls.log"
        pid_file = tmpdir / "guest-relay.pid"
        fake_podman.write_text(
            f"""#!/bin/sh
printf 'call\\n' >> '{call_log}'
case "$1" in
exec)
    shift
    while [ "$#" -gt 0 ] && [ "$1" != "--" ]; do shift; done
    [ "$#" -gt 0 ] && shift
    echo "$$" > '{pid_file}'
    exec "$@"
    ;;
*)
    exit 2
    ;;
esac
""",
            encoding="utf-8",
        )
        fake_podman.chmod(0o755)
        host_sock = tmpdir / "diag.sock"
        relay_err = open(tmpdir / "relay.err", "w", encoding="utf-8")
        relay = subprocess.Popen(
            [
                sys.executable, str(HELPER), "relay",
                "--podman", str(fake_podman),
                "--container", "xc-tv-test",
                "--socket", str(host_sock),
                "--guest-socket", str(bridge.socket_path),
                "--response-timeout", "5",
            ],
            cwd=str(NATIVE_APP),
            stdout=relay_err,
            stderr=relay_err,
            text=True,
        )
        ok = wait_for_socket(host_sock, relay)
        if not ok:
            relay.wait(timeout=2)
            relay_err.close()
            detail = (tmpdir / "relay.err").read_text(encoding="utf-8")
            raise AssertionError(f"relay did not start: rc={relay.returncode} stderr={detail}")

        # Host CLI commands traverse the persistent relay to the mock guest diagnostics socket.
        r = run_cli(host_sock, "ping")
        check(r.returncode == 0 and json.loads(r.stdout)["pong"] is True, f"relay ping: {r.stderr}")
        r = run_cli(host_sock, "state")
        check(r.returncode == 0 and json.loads(r.stdout)["screen"] == "home", f"relay state: {r.stderr}")
        r = run_cli(host_sock, "logs", "--grep", "slow frame")
        payload = json.loads(r.stdout)
        check(r.returncode == 0 and len(payload["logs"]) == 1 and payload["logs"][0]["tag"] == "ui",
              f"relay logs filter: {r.stdout} {r.stderr}")

        # Assertion scenarios run through the relay without spawning extra guest shells.
        scenario_file = tmpdir / "relay-scenario.json"
        scenario_file.write_text(
            json.dumps(
                {
                    "name": "e2e-relay-test-" + str(os.getpid()),
                    "steps": [
                        {"expect": {"screen": "home", "stream.active": {"eq": False}}},
                        {"marker": "relay-fresh"},
                        {"log_contains": {"grep": "relay-fresh", "level": "info", "tag": "marker"}},
                        {"log_absent": {"level": "error"}},
                    ],
                }
            ),
            encoding="utf-8",
        )
        if out_dir.exists():
            shutil.rmtree(out_dir)
        r = run_cli(host_sock, "scenario", str(scenario_file), "--out-dir", str(out_dir))
        check(r.returncode == 0, f"relay scenario failed: {r.stdout} {r.stderr}")
        calls = call_log.read_text(encoding="utf-8").splitlines()
        check(len(calls) == 1, f"persistent relay must keep one guest shell, got {len(calls)} spawns")
        guest_pid = int(pid_file.read_text(encoding="utf-8").strip())
        check(process_alive(guest_pid), "guest relay process should be alive while relay runs")

        # SIGTERM removes the host socket and terminates the guest relay process group.
        relay.terminate()
        rc = relay.wait(timeout=5)
        relay_err.close()
        relay = None
        check(rc == 0, f"relay clean exit: {rc}")
        check(not host_sock.exists(), "relay must remove host socket on exit")
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline and process_alive(guest_pid):
            time.sleep(0.05)
        check(not process_alive(guest_pid), "relay must not leave a lingering guest shell process")

        # A missing guest diagnostics socket returns a clear relay error, not a hang.
        missing_sock = tmpdir / "missing.sock"
        host_sock2 = tmpdir / "diag2.sock"
        relay_err2 = open(tmpdir / "relay2.err", "w", encoding="utf-8")
        relay2 = subprocess.Popen(
            [
                sys.executable, str(HELPER), "relay",
                "--podman", str(fake_podman),
                "--container", "xc-tv-test",
                "--socket", str(host_sock2),
                "--guest-socket", str(missing_sock),
                "--response-timeout", "5",
            ],
            cwd=str(NATIVE_APP),
            stdout=relay_err2,
            stderr=relay_err2,
            text=True,
        )
        check(wait_for_socket(host_sock2, relay2), "second relay did not start")
        start = time.monotonic()
        r = run_cli(host_sock2, "ping")
        elapsed = time.monotonic() - start
        check(r.returncode != 0 and "relay_error" in r.stderr and elapsed < 3.0,
              f"missing guest socket error: rc={r.returncode} elapsed={elapsed} stderr={r.stderr}")
        relay2.terminate()
        relay2.wait(timeout=5)
        relay_err2.close()
        relay2 = None
        check(not host_sock2.exists(), "second relay must remove its socket")

        # IPK identity verification: preview metadata passes; release/mislabeled/malformed IPKs fail.
        preview_ipk = tmpdir / "preview.ipk"
        make_ipk(preview_ipk, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview")
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(preview_ipk)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 0, f"preview IPK verify failed: {r.stderr}")
        info = json.loads(r.stdout)
        check(info["app_id"] == "io.github.batjeciftci.openxcloud.preview" and info["version"] == "0.3.2",
              f"preview IPK verify output: {info}")
        release_ipk = tmpdir / "release.ipk"
        make_ipk(release_ipk, "io.github.batjeciftci.openxcloud", "OpenXCloud")
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(release_ipk)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode != 0 and "expected preview app id" in r.stderr,
              f"release IPK must be refused: {r.returncode} {r.stderr}")
        renamed_release = tmpdir / "io.github.batjeciftci.openxcloud.preview_0.3.2_arm.ipk"
        shutil.copy2(release_ipk, renamed_release)
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(renamed_release)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode != 0 and "expected preview app id" in r.stderr,
              f"renamed release IPK must be refused by content: {r.returncode} {r.stderr}")
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(tmpdir / "missing.ipk")],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode != 0 and "IPK not found" in r.stderr, f"missing IPK error: {r.stderr}")
        non_object = tmpdir / "non-object.ipk"
        make_ipk(non_object, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview",
                 appinfo_value=["not", "an", "object"])
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(non_object)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 2 and "appinfo.json must be a JSON object" in r.stderr
              and "Traceback" not in r.stderr, f"non-object appinfo error: {r.returncode} {r.stderr}")
        malformed = tmpdir / "malformed.ipk"
        make_ipk(malformed, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview",
                 packageinfo_value=b"{not-json")
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(malformed)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 2 and "packageinfo.json is not valid JSON" in r.stderr
              and "Traceback" not in r.stderr, f"malformed packageinfo error: {r.returncode} {r.stderr}")
        traversal = tmpdir / "traversal.ipk"
        make_ipk(traversal, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview",
                 extra_members=["../outside"])
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(traversal)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 2 and "unsafe tar member path" in r.stderr
              and "Traceback" not in r.stderr, f"tar traversal error: {r.returncode} {r.stderr}")
        absolute = tmpdir / "absolute.ipk"
        make_ipk(absolute, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview",
                 extra_members=["/etc/passwd"])
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(absolute)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 2 and "unsafe tar member path" in r.stderr
              and "Traceback" not in r.stderr, f"absolute tar path error: {r.returncode} {r.stderr}")
        symlink_ipk = tmpdir / "symlink.ipk"
        make_ipk(symlink_ipk, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview",
                 extra_links=[("sym", "usr/palm/applications/io.github.batjeciftci.openxcloud.preview/conf/tokens.json",
                               "/etc/passwd")])
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(symlink_ipk)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 2 and "archive link member is not allowed" in r.stderr
              and "Traceback" not in r.stderr, f"symlink member error: {r.returncode} {r.stderr}")
        hardlink_ipk = tmpdir / "hardlink.ipk"
        make_ipk(hardlink_ipk, "io.github.batjeciftci.openxcloud.preview", "OpenXCloud Preview",
                 extra_links=[("hard", "usr/palm/applications/io.github.batjeciftci.openxcloud.preview/conf/hard",
                               "usr/palm/applications/io.github.batjeciftci.openxcloud/appinfo.json")])
        r = subprocess.run(
            [sys.executable, str(HELPER), "verify-ipk", str(hardlink_ipk)],
            cwd=str(NATIVE_APP), capture_output=True, text=True,
        )
        check(r.returncode == 2 and "archive link member is not allowed" in r.stderr
              and "Traceback" not in r.stderr, f"hardlink member error: {r.returncode} {r.stderr}")

        # Harness install must reject a release IPK before starting a VM or invoking podman.
        dist_dir = NATIVE_APP / "dist"
        dist_existed = dist_dir.exists()
        dist_tmp = dist_dir / ("e2e-test-" + str(os.getpid()))
        bad_podman = tmpdir / "must-not-run-podman"
        bad_calls = tmpdir / "bad-podman-calls.txt"
        bad_podman.write_text(
            f"#!/bin/sh\nprintf '%s\\n' \"$*\" >> '{bad_calls}'\nexit 99\n",
            encoding="utf-8",
        )
        bad_podman.chmod(0o755)
        try:
            dist_tmp.mkdir(parents=True, exist_ok=True)
            release_in_dist = dist_tmp / "preview_0.3.2_arm.ipk"
            shutil.copy2(release_ipk, release_in_dist)
            env = dict(os.environ)
            env["XC_E2E_PODMAN"] = str(bad_podman)
            r = subprocess.run(
                [str(HARNESS), "install", "--ipk", str(release_in_dist)],
                cwd=str(NATIVE_APP), env=env, capture_output=True, text=True,
            )
            check(r.returncode != 0, f"harness must reject release IPK: {r.stdout} {r.stderr}")
            check("not a valid OpenXCloud Preview package" in r.stderr,
                  f"harness release IPK message: {r.stderr}")
            check(not bad_calls.exists(), "IPK verification must happen before any podman/VM call")
            r = subprocess.run(
                [str(HARNESS), "run", "--ipk", str(release_in_dist), "--scenario", "app-sweep"],
                cwd=str(NATIVE_APP), env=env, input="\n", capture_output=True, text=True,
            )
            check(r.returncode != 0 and "not a valid OpenXCloud Preview package" in r.stderr,
                  f"harness run must reject release IPK before VM call: {r.stdout} {r.stderr}")
            check(not bad_calls.exists(), "harness run must verify IPK before any podman/VM call")
        finally:
            shutil.rmtree(dist_tmp, ignore_errors=True)
            if not dist_existed and dist_dir.is_dir() and not any(dist_dir.iterdir()):
                dist_dir.rmdir()

        # --smoke implies fast/assertion-only; --screenshots overrides it. Stub podman + mock bridge.
        smoke_bridge = MockBridge(
            {"screen": "home", "modal": "none", "idle": True,
             "input": {"pending_virtual": 0}, "stream": {"active": False}},
            [{"seq": 1, "time": "t1", "level": "info", "tag": "diag", "message": "ready"}],
        )
        smoke_tmp = tmpdir / "smoke"
        smoke_tmp.mkdir()
        smoke_calls = smoke_tmp / "calls.log"
        smoke_podman = smoke_tmp / "podman"
        smoke_podman.write_text(
            f"""#!/bin/sh
printf '%s\\n' "$*" >> '{smoke_calls}'
case "$1" in
inspect) echo true; exit 0 ;;
exec)
    shift
    if [ "$1" = "-i" ]; then
        shift; shift; shift; shift; shift; shift
        exec sh -c "$3" "$4" "$5" '{smoke_bridge.socket_path}'
    fi
    exit 0
    ;;
*) exit 2 ;;
esac
""",
            encoding="utf-8",
        )
        smoke_podman.chmod(0o755)
        smoke_scenario = smoke_tmp / "smoke-scenario.json"
        smoke_scenario.write_text(
            json.dumps(
                {
                    "name": "smoke-check-" + str(os.getpid()),
                    "timeout": 10,
                    "steps": [
                        {"wait_state": {"screen": "home"}},
                        {"expect": {"screen": "home", "stream.active": {"eq": False}}},
                        {"marker": "smoke-marker"},
                        {"log_contains": "smoke-marker"},
                        {"checkpoint": "cp-smoke"},
                        {"screenshot": "shot-smoke"},
                    ],
                }
            ),
            encoding="utf-8",
        )
        smoke_env = dict(os.environ)
        smoke_env["XC_E2E_PODMAN"] = str(smoke_podman)
        smoke_env["TMPDIR"] = str(smoke_tmp)
        run_dir = REPO_ROOT / ".local" / "e2e" / ("smoke-fast-test-" + str(os.getpid()))
        shutil.rmtree(run_dir, ignore_errors=True)
        before_reqs = len(smoke_bridge.requests)
        try:
            r = subprocess.run(
                [str(HARNESS), "smoke", "--scenario", str(smoke_scenario),
                 "--run-name", run_dir.name],
                cwd=str(NATIVE_APP), env=smoke_env, capture_output=True, text=True, timeout=30,
            )
            check(r.returncode == 0, f"smoke fast run failed: {r.stdout} {r.stderr}")
            meta = json.loads((run_dir / "run.json").read_text(encoding="utf-8"))
            check(meta.get("fast") is True and meta["ok"] is True, f"smoke must imply fast: {meta}")
            check(not any(req["cmd"] == "screenshot" for req in smoke_bridge.requests[before_reqs:]),
                  "smoke fast must not send screenshot requests")
            cp = run_dir / "scenarios" / ("smoke-check-" + str(os.getpid())) / "checkpoints" / "cp-smoke"
            check((cp / "state.json").is_file() and (cp / "logs.json").is_file(),
                  "smoke fast checkpoint state/logs")
            check(not (cp / "screenshot.png").exists() and not (cp / "screenshot-error.txt").exists(),
                  "smoke fast must skip checkpoint screenshots")
            check(not (run_dir / "final-screenshot.png").exists(),
                  "smoke fast must skip final screenshot")
            relay_output = (run_dir / "relay.out").read_text(encoding="utf-8")
            socket_lines = [line for line in relay_output.splitlines() if "listening on " in line]
            check(socket_lines, f"relay socket log missing: {relay_output}")
            sock_path = Path(socket_lines[-1].split("listening on ", 1)[1].split(" ->", 1)[0])
            check(not sock_path.exists() and not sock_path.parent.exists(),
                  f"host socket temp dir must be cleaned: {sock_path}")
            calls_text = smoke_calls.read_text(encoding="utf-8")
            check("ares-install" not in calls_text and "ares-launch" not in calls_text,
                  f"smoke fast must not install/launch: {calls_text}")
        finally:
            shutil.rmtree(run_dir, ignore_errors=True)

        run_dir = REPO_ROOT / ".local" / "e2e" / ("smoke-full-test-" + str(os.getpid()))
        shutil.rmtree(run_dir, ignore_errors=True)
        before_reqs = len(smoke_bridge.requests)
        try:
            r = subprocess.run(
                [str(HARNESS), "--smoke", "--screenshots", "--scenario", str(smoke_scenario),
                 "--run-name", run_dir.name],
                cwd=str(NATIVE_APP), env=smoke_env, capture_output=True, text=True, timeout=30,
            )
            check(r.returncode == 0, f"smoke --screenshots run failed: {r.stdout} {r.stderr}")
            cp = run_dir / "scenarios" / ("smoke-check-" + str(os.getpid())) / "checkpoints" / "cp-smoke"
            check((cp / "screenshot.png").is_file(), "smoke --screenshots must capture checkpoint screenshot")
            check((run_dir / "final-screenshot.png").is_file(), "smoke --screenshots must capture final screenshot")
            check(any(req["cmd"] == "screenshot" for req in smoke_bridge.requests[before_reqs:]),
                  "smoke --screenshots must send screenshot requests")
        finally:
            shutil.rmtree(run_dir, ignore_errors=True)
        smoke_bridge.close()

        # containers.sh tv up must start a stopped tv1 when the TV container already runs.
        fake_bin = tmpdir / "bin"
        fake_bin.mkdir()
        vm_state = tmpdir / "tv1-running"
        container_calls = tmpdir / "container-calls.txt"
        fake_podman_container = fake_bin / "podman"
        fake_podman_container.write_text(
            f"""#!/bin/sh
printf '%s\\n' "$*" >> '{container_calls}'
case "$1" in
inspect) echo true; exit 0 ;;
exec)
    shift
    shift
    [ "$1" = beanjar ] || exit 2
    shift
    case "$1" in
    show)
        if [ -f '{vm_state}' ]; then
            printf '{{"name":"tv1","state":"Running"}}\\n'
        else
            printf '{{"name":"tv1","state":"Off"}}\\n'
        fi
        exit 0
        ;;
    start) : > '{vm_state}'; echo "tv1: running"; exit 0 ;;
    ares-shell) [ -f '{vm_state}' ] && exit 0 || exit 1 ;;
    vnc) exit 0 ;;
    *) exit 2 ;;
    esac
    ;;
*) exit 2 ;;
esac
""",
            encoding="utf-8",
        )
        fake_podman_container.chmod(0o755)
        env = dict(os.environ)
        env["PATH"] = str(fake_bin) + os.pathsep + env.get("PATH", "")
        env["XC_TV_STATE"] = str(tmpdir / "state")
        env["XC_TV_BOOT_TIMEOUT"] = "5"
        r = subprocess.run(
            [str(NATIVE_APP / "tools" / "containers.sh"), "tv", "up"],
            cwd=str(NATIVE_APP), env=env, capture_output=True, text=True,
        )
        check(r.returncode == 0 and "tv container ready" in r.stdout,
              f"containers tv up failed: {r.stdout} {r.stderr}")
        calls = container_calls.read_text(encoding="utf-8")
        check("beanjar show tv1 --json" in calls, f"tv up must inspect VM state: {calls}")
        check("beanjar start tv1" in calls, f"tv up must start stopped tv1: {calls}")
        check("beanjar create" not in calls and "wipe" not in calls,
              f"tv up must not recreate/reset VM: {calls}")
        check(vm_state.exists(), "stub VM should be running after tv up")
        r = subprocess.run(
            [str(NATIVE_APP / "tools" / "containers.sh"), "tv", "up"],
            cwd=str(NATIVE_APP), env=env, capture_output=True, text=True,
        )
        check(r.returncode == 0, f"second containers tv up failed: {r.stderr}")
        calls = container_calls.read_text(encoding="utf-8")
        check(calls.count("beanjar start tv1") == 1, f"running tv1 must not be started twice: {calls}")

        # A failing guest shell exposes its stderr in relay diagnostics instead of hanging.
        failing_podman = tmpdir / "failing-podman"
        failing_podman.write_text("#!/bin/sh\necho 'python3: not found' >&2\nexit 127\n", encoding="utf-8")
        failing_podman.chmod(0o755)
        host_sock3 = tmpdir / "diag3.sock"
        relay_err3 = open(tmpdir / "relay3.err", "w", encoding="utf-8")
        relay3 = subprocess.Popen(
            [
                sys.executable, str(HELPER), "relay",
                "--podman", str(failing_podman),
                "--container", "xc-tv-test",
                "--socket", str(host_sock3),
                "--guest-socket", str(missing_sock),
                "--response-timeout", "2",
            ],
            cwd=str(NATIVE_APP),
            stdout=relay_err3,
            stderr=relay_err3,
            text=True,
        )
        check(wait_for_socket(host_sock3, relay3), "third relay did not start")
        r = run_cli(host_sock3, "ping")
        check(r.returncode != 0 and "relay_error" in r.stderr, f"failed guest shell response: {r.stderr}")
        relay3.terminate()
        relay3.wait(timeout=5)
        relay_err3.close()
        relay3 = None
        detail = (tmpdir / "relay3.err").read_text(encoding="utf-8")
        check("python3: not found" in detail, f"relay log must carry guest stderr: {detail}")

        # An overlong host socket path fails with a clear relay diagnostic.
        long_sock = tmpdir / ("long-" + "x" * 120 + ".sock")
        r = subprocess.run(
            [
                sys.executable, str(HELPER), "relay",
                "--podman", str(fake_podman),
                "--container", "xc-tv-test",
                "--socket", str(long_sock),
                "--guest-socket", str(bridge.socket_path),
            ],
            cwd=str(NATIVE_APP), capture_output=True, text=True, timeout=10,
        )
        check(r.returncode != 0 and "cannot bind host socket" in r.stderr,
              f"long host socket error: {r.returncode} {r.stderr}")

        # Harness syntax and argument validation do not require podman or a VM.
        r = subprocess.run(["bash", "-n", str(HARNESS)], capture_output=True, text=True)
        check(r.returncode == 0, f"harness syntax: {r.stderr}")
        r = subprocess.run([str(HARNESS), "--help"], cwd=str(NATIVE_APP), capture_output=True, text=True)
        check(r.returncode == 0 and "--fast" in r.stdout and "--scenario" in r.stdout
              and "--screenshots" in r.stdout and "--no-screenshots" in r.stdout,
              f"harness help: {r.stdout} {r.stderr}")
        for args in (
            ["--unknown-option"],
            ["--ready-timeout", "nope"],
            ["--fast", "--build"],
        ):
            r = subprocess.run([str(HARNESS), *args], cwd=str(NATIVE_APP), capture_output=True, text=True)
            check(r.returncode != 0, f"harness must reject {args}: {r.stdout} {r.stderr}")
        r = subprocess.run(
            [str(NATIVE_APP / "tools" / "containers.sh"), "tv", "name"],
            cwd=str(NATIVE_APP),
            capture_output=True,
            text=True,
        )
        check(r.returncode == 0 and r.stdout.strip().startswith("xc-tv-"),
              f"containers tv name: {r.stdout} {r.stderr}")
    finally:
        for proc in (relay, relay2, relay3):
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
        shutil.rmtree(out_dir, ignore_errors=True)
        shutil.rmtree(tmpdir, ignore_errors=True)
        bridge.close()
    print(f"e2e beanjar harness: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
