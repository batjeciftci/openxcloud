#!/usr/bin/env python3
"""Host-side tests for the Beanjar E2E relay and harness argument handling.

Uses a mock diagnostics Unix socket and a stub `podman` executable that runs the guest
relay command locally; no VM or container is touched.
"""
import json
import os
import shutil
import subprocess
import sys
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
                        {"log_contains": {"grep": "relay test ready", "level": "info", "tag": "diag"}},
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

        # Harness syntax and argument validation do not require podman or a VM.
        r = subprocess.run(["bash", "-n", str(HARNESS)], capture_output=True, text=True)
        check(r.returncode == 0, f"harness syntax: {r.stderr}")
        r = subprocess.run([str(HARNESS), "--help"], cwd=str(NATIVE_APP), capture_output=True, text=True)
        check(r.returncode == 0 and "--fast" in r.stdout and "--scenario" in r.stdout,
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
        for proc in (relay, relay2):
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
