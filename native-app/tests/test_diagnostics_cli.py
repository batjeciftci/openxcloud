#!/usr/bin/env python3
"""Host-side CLI tests for wait timeouts, framing, leases and .local artifact handling.

Uses a small mock Unix-socket bridge; no TV or SDL needed.
"""
import base64
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
NATIVE_APP = HERE.parent
REPO_ROOT = NATIVE_APP.parent
CLI = NATIVE_APP / "tools" / "xc-diag"


def make_bmp_1x1():
    data = bytes([10, 20, 30, 40])
    header = b"BM" + struct.pack("<IHHI", 54 + len(data), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, 1, 1, 1, 32, 0, len(data), 2835, 2835, 0, 0)
    return header + info + data


class MockBridge:
    def __init__(self, state):
        self.state = state
        self.requests = []
        self.lock = threading.Lock()
        self.tmpdir = Path(tempfile.mkdtemp(prefix="xc-diag-cli-"))
        self.socket_path = self.tmpdir / "bridge.sock"
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(str(self.socket_path))
        self.sock.listen(8)
        self.sock.settimeout(0.1)
        self.stop_event = threading.Event()
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self):
        while not self.stop_event.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                buf = b""
                while b"\n" not in buf:
                    try:
                        data = conn.recv(65536)
                    except OSError:
                        data = b""
                    if not data:
                        break
                    buf += data
                if b"\n" not in buf:
                    continue
                req = json.loads(buf.split(b"\n", 1)[0].decode("utf-8"))
                with self.lock:
                    self.requests.append(req)
                try:
                    resp = self._respond(req)
                except Exception as exc:  # pragma: no cover - test diagnostics
                    resp = {"id": req.get("id", 0), "ok": False, "error": "mock", "message": str(exc)}
                conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))

    def _respond(self, req):
        rid = req.get("id", 0)
        cmd = req.get("cmd")
        if cmd in ("ping",):
            return {"id": rid, "ok": True, "pong": True, "protocol": 1}
        if cmd == "state":
            return {"id": rid, "ok": True, "state": self.state}
        if cmd == "act":
            return {"id": rid, "ok": True, "accepted": True, "action": req.get("action")}
        if cmd == "logs":
            return {"id": rid, "ok": True, "logs": [], "next": 0, "latest": 0}
        if cmd == "marker":
            return {"id": rid, "ok": True, "seq": 1}
        if cmd == "lock":
            return {"id": rid, "ok": True, "lease": "mock-lease", "owner": req.get("owner"), "ttl_ms": 30000}
        if cmd == "unlock":
            return {"id": rid, "ok": True, "released": True}
        if cmd == "panic":
            return {"id": rid, "ok": True, "panic": True, "lease_released": True, "applied": True}
        if cmd == "resume":
            return {"id": rid, "ok": True, "panic": False}
        if cmd == "screenshot":
            return {
                "id": rid,
                "ok": True,
                "image": {
                    "mode": req.get("mode", "ui"),
                    "mime": "image/bmp",
                    "width": 1,
                    "height": 1,
                    "size": 58,
                    "data_b64": base64.b64encode(make_bmp_1x1()).decode("ascii"),
                    "note": "mock capture",
                },
            }
        return {"id": rid, "ok": False, "error": "unknown", "message": "unknown"}

    def close(self):
        self.stop_event.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)
        shutil.rmtree(self.tmpdir, ignore_errors=True)


def run_cli(socket_path, *args, timeout=20):
    return subprocess.run(
        [sys.executable, str(CLI), "--socket", str(socket_path), *args],
        cwd=str(REPO_ROOT),
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def main():
    checks = 0

    def check(cond, message):
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError(message)

    state = {
        "screen": "home",
        "modal": "none",
        "idle": True,
        "focus": {"path": "home/cloud", "kind": "none", "id": "", "label": ""},
        "input": {"pending_virtual": 0, "pointer_x": 0, "pointer_y": 0},
        "stream": {"pip": False},
    }
    bridge = MockBridge(state)
    try:
        # wait-state succeeds when the predicate matches.
        r = run_cli(bridge.socket_path, "wait-state", "screen=home", "modal=none", "--timeout", "2", "--interval", "0.05")
        check(r.returncode == 0, f"wait-state success failed: {r.stderr}")
        check(json.loads(r.stdout)["matched"] is True, "wait-state output")
        check(all(req["cmd"] == "state" for req in bridge.requests), "wait-state polls state")

        # wait-screen aliases and no-modal option.
        r = run_cli(bridge.socket_path, "wait_screen", "home", "--require-no-modal", "--timeout", "2")
        check(r.returncode == 0, f"wait-screen failed: {r.stderr}")

        # wait-state times out promptly with the requested bound (no server-side sleep).
        start = time.monotonic()
        r = run_cli(bridge.socket_path, "wait-state", "screen=settings", "--timeout", "0.25", "--interval", "0.05")
        elapsed = time.monotonic() - start
        check(r.returncode == 2, f"wait-state timeout exit code: {r.returncode} {r.stderr}")
        check("timeout" in r.stderr, f"wait-state timeout stderr: {r.stderr}")
        check(0.2 <= elapsed < 4.0, f"wait-state timeout elapsed {elapsed}")

        # wait-idle waits for idle=true and no pending virtual input.
        r = run_cli(bridge.socket_path, "wait_idle", "--timeout", "2")
        check(r.returncode == 0, f"wait-idle failed: {r.stderr}")
        bridge.state["idle"] = False
        start = time.monotonic()
        r = run_cli(bridge.socket_path, "wait-idle", "--timeout", "0.2", "--interval", "0.05")
        check(r.returncode == 2 and time.monotonic() - start < 4.0, "wait-idle timeout")
        bridge.state["idle"] = True

        # act sends strict compact JSON fields (hyphen normalized to underscore).
        r = run_cli(bridge.socket_path, "act", "page-down")
        check(r.returncode == 0, f"act failed: {r.stderr}")
        req = bridge.requests[-1]
        check(req["cmd"] == "act" and req["action"] == "page_down", f"act framing: {req}")
        r = run_cli(bridge.socket_path, "act", "tab", "--value", "settings", "--lease", "lease-1")
        check(r.returncode == 0, f"act tab failed: {r.stderr}")
        req = bridge.requests[-1]
        check(req.get("value") == "settings" and req.get("lease") == "lease-1", f"act tab fields: {req}")

        # lock/unlock/panic/resume commands round-trip.
        r = run_cli(bridge.socket_path, "lock", "--owner", "tester", "--ttl", "5")
        check(r.returncode == 0 and json.loads(r.stdout)["lease"] == "mock-lease", "lock output")
        check(bridge.requests[-1]["ttl_ms"] == 5000, "lock ttl conversion")
        r = run_cli(bridge.socket_path, "unlock", "--lease", "mock-lease")
        check(r.returncode == 0, "unlock")
        r = run_cli(bridge.socket_path, "panic")
        check(r.returncode == 0, "panic")
        r = run_cli(bridge.socket_path, "resume")
        check(r.returncode == 0, "resume")

        # Artifacts must stay under the git-ignored .local/ directory.
        outside = bridge.tmpdir / "outside.png"
        r = run_cli(bridge.socket_path, "screenshot", "--out", str(outside))
        check(r.returncode == 2, f"screenshot outside .local exit: {r.returncode} {r.stderr}")
        check("artifact_path" in r.stderr, f"screenshot outside .local error: {r.stderr}")
        check(not outside.exists(), "screenshot outside .local must not be written")

        # Scenario holds the lease, saves state/logs/screenshot checkpoints under .local, releases lease.
        scenario_file = bridge.tmpdir / "scenario.json"
        scenario_file.write_text(
            json.dumps(
                {
                    "name": "cli-test-" + str(os.getpid()),
                    "steps": [
                        {"wait_state": {"screen": "home"}},
                        {"act": "right"},
                        {"marker": "step.done"},
                        {"checkpoint": "cp-01"},
                    ],
                }
            ),
            encoding="utf-8",
        )
        scenario_dir = REPO_ROOT / ".local" / "diagnostics" / ("cli-test-" + str(os.getpid()))
        if scenario_dir.exists():
            shutil.rmtree(scenario_dir)
        try:
            r = run_cli(bridge.socket_path, "scenario", str(scenario_file), "--timeout", "2")
            check(r.returncode == 0, f"scenario failed: {r.stdout} {r.stderr}")
            cp = scenario_dir / "checkpoints" / "cp-01"
            check((cp / "state.json").is_file(), "scenario state checkpoint")
            check((cp / "logs.json").is_file(), "scenario logs checkpoint")
            check((cp / "screenshot.png").is_file(), "scenario screenshot converted to PNG")
            check((cp / "screenshot.json").is_file(), "scenario screenshot meta")
            script = json.loads((scenario_dir / "lease.json").read_text(encoding="utf-8"))
            check(script["owner"] == "scenario:cli-test-" + str(os.getpid()), "scenario lease owner")
            cmds = [req["cmd"] for req in bridge.requests]
            check("lock" in cmds and "unlock" in cmds, "scenario locks and unlocks")
            act_req = [req for req in bridge.requests if req["cmd"] == "act"][-1]
            check(act_req.get("lease") == "mock-lease", "scenario act carries lease")
        finally:
            shutil.rmtree(scenario_dir, ignore_errors=True)
    finally:
        bridge.close()
    print(f"diagnostics CLI: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
