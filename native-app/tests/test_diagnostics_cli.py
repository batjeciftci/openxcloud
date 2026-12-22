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
    def __init__(self, state, logs=None):
        self.state = state
        self.logs = list(logs or [])
        self.requests = []
        self.lock = threading.Lock()
        self.busy_lease = False
        self.action_interval = 0.0
        self.last_action_at = None
        self.accepted_actions = []
        self.rate_limited_count = 0
        self.force_rate_limits = 0
        self.force_retry_ms = None
        self.screenshot_failures = 0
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
            with self.lock:
                now = time.monotonic()
                if self.force_rate_limits > 0:
                    self.force_rate_limits -= 1
                    self.rate_limited_count += 1
                    retry_ms = 120 if self.force_retry_ms is None else self.force_retry_ms
                    return {"id": rid, "ok": False, "error": "rate_limited",
                            "message": "actions are rate limited", "retry_ms": retry_ms}
                if self.action_interval > 0 and self.last_action_at is not None:
                    elapsed = now - self.last_action_at
                    if elapsed < self.action_interval:
                        self.rate_limited_count += 1
                        retry_ms = max(1, int((self.action_interval - elapsed) * 1000) + 1)
                        return {"id": rid, "ok": False, "error": "rate_limited",
                                "message": "actions are rate limited", "retry_ms": retry_ms}
                if self.action_interval > 0:
                    self.last_action_at = now
                self.accepted_actions.append((req.get("action"), req.get("value")))
            return {"id": rid, "ok": True, "accepted": True, "action": req.get("action")}
        if cmd == "logs":
            since = req.get("since", 0)
            limit = max(1, min(200, req.get("limit", 100)))
            records = []
            for record in self.logs:
                if record.get("seq", 0) <= since:
                    continue
                if req.get("level") and record.get("level") != req["level"]:
                    continue
                if req.get("tag") and record.get("tag") != req["tag"]:
                    continue
                needle = req.get("grep")
                if needle and needle not in record.get("message", "") and needle not in record.get("tag", ""):
                    continue
                records.append(record)
                if len(records) >= limit:
                    break
            next_seq = records[-1]["seq"] if records else since
            latest = max((record.get("seq", 0) for record in self.logs), default=0)
            return {"id": rid, "ok": True, "logs": records, "next": next_seq, "latest": latest}
        if cmd == "marker":
            name = req.get("name", "")
            detail = req.get("detail") or ""
            message = name + (": " + detail if detail else "")
            with self.lock:
                seq = max((record.get("seq", 0) for record in self.logs), default=0) + 1
                self.logs.append({"seq": seq, "time": "t", "level": "info", "tag": "marker",
                                  "message": message})
            return {"id": rid, "ok": True, "seq": seq}
        if cmd == "lock":
            if self.busy_lease:
                return {"id": rid, "ok": False, "error": "lease_busy",
                        "message": "another worker holds the TV automation lease"}
            return {"id": rid, "ok": True, "lease": "mock-lease", "owner": req.get("owner"), "ttl_ms": 30000}
        if cmd == "unlock":
            return {"id": rid, "ok": True, "released": True}
        if cmd == "panic":
            return {"id": rid, "ok": True, "panic": True, "lease_released": True, "applied": True}
        if cmd == "resume":
            return {"id": rid, "ok": True, "panic": False}
        if cmd == "screenshot":
            if self.screenshot_failures > 0:
                self.screenshot_failures -= 1
                return {"id": rid, "ok": False, "error": "timeout",
                        "message": "screenshot request timed out"}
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
        "stream": {
            "pip": False,
            "active": False,
            "stats": {"video_queue_overflows": 0, "keyframes": 12, "scale": 1.5},
        },
        "settings": {"logs": 1},
    }
    logs = [
        {"seq": 1, "time": "t1", "level": "info", "tag": "diag", "message": "bridge ready"},
        {"seq": 2, "time": "t2", "level": "warn", "tag": "ui", "message": "slow frame"},
        {"seq": 3, "time": "t3", "level": "error", "tag": "net", "message": "network timeout"},
    ]
    bridge = MockBridge(state, logs)
    cleanup_dirs = []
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

        pid_suffix = str(os.getpid())

        def run_scenario(name, steps, extra=(), socket_path=None):
            path = bridge.tmpdir / (name + ".json")
            path.write_text(json.dumps({"name": name, "steps": steps}), encoding="utf-8")
            out_dir = REPO_ROOT / ".local" / "diagnostics" / name
            if out_dir.exists():
                shutil.rmtree(out_dir)
            cleanup_dirs.append(out_dir)
            start = time.monotonic()
            result = run_cli(socket_path or bridge.socket_path, "scenario", str(path), *extra, timeout=10)
            return result, out_dir, time.monotonic() - start

        # State expect operators match once and fail immediately with clear messages.
        baseline_seq = max((record.get("seq", 0) for record in bridge.logs), default=0)
        before = len(bridge.requests)
        r, assert_dir, _ = run_scenario(
            "cli-assert-" + pid_suffix,
            [
                {"marker": "fresh-entry", "detail": "after baseline"},
                {
                    "expect": {
                        "screen": "home",
                        "modal": {"ne": "settings"},
                        "stream.pip": {"eq": False},
                        "stream.stats.video_queue_overflows": {"le": 0},
                        "stream.stats.keyframes": {"gt": 10, "ge": 12, "lt": 13, "le": 12},
                        "stream.stats.scale": {"eq": 1.5},
                        "focus.id": {"eq": ""},
                        "focus.path": {"exists": True},
                        "missing.path": {"exists": False},
                        "settings.logs": {"ne": 0},
                    }
                },
                {"log_contains": {"grep": "fresh-entry", "level": "info", "tag": "marker"}},
                {"log_contains": {"grep": "slow frame", "level": "warn", "tag": "ui", "since": 1}},
                {"log_contains": {"grep": "bridge ready", "since": 0}},
                {"log_absent": {"level": "error"}},
                {"log_absent": {"grep": "ready", "tag": "diag", "since": 1}},
            ],
        )
        check(r.returncode == 0, f"expect/log assertions failed: {r.stdout} {r.stderr}")
        check(not (assert_dir / "error.json").exists(), "passing assertions must not write error.json")
        state_reqs = [req for req in bridge.requests[before:] if req["cmd"] == "state"]
        check(len(state_reqs) == 1, f"expect must query state once, got {len(state_reqs)}")
        log_reqs = [req for req in bridge.requests[before:] if req["cmd"] == "logs"]
        check(any(
            req.get("grep") == "fresh-entry" and req.get("since") == baseline_seq
            for req in log_reqs
        ), f"log_contains must default to the scenario log baseline {baseline_seq}: {log_reqs}")
        check(any(
            req.get("level") == "error" and req.get("since") == baseline_seq
            for req in log_reqs
        ), f"log_absent must default to the scenario log baseline {baseline_seq}: {log_reqs}")
        check(any(
            req.get("grep") == "slow frame" and req.get("level") == "warn" and req.get("tag") == "ui"
            and req.get("since") == 1 for req in log_reqs
        ), f"log_contains filter fields not forwarded: {log_reqs}")

        # A wrong expectation fails with assertion code and one state read, not a wait timeout.
        before = len(bridge.requests)
        r, fail_dir, elapsed = run_scenario(
            "cli-assert-fail-" + pid_suffix,
            [{"expect": {"screen": {"eq": "settings"}, "focus.id": {"exists": False}}}],
        )
        check(r.returncode == 1, f"failed expect exit code: {r.returncode} {r.stderr}")
        check("state assertion failed" in r.stderr and "screen" in r.stderr, f"expect error message: {r.stderr}")
        check("actual home" in r.stderr and "actual present" in r.stderr, f"expect error detail: {r.stderr}")
        check(elapsed < 2.0, f"expect failure must be immediate, took {elapsed}")
        error = json.loads((fail_dir / "error.json").read_text(encoding="utf-8"))
        check(error.get("code") == "assertion", f"expect error code: {error}")
        cmds = [req["cmd"] for req in bridge.requests[before:]]
        check(cmds.count("state") == 2, "failed expect reads state once and once for failure evidence")
        check("panic" in cmds, "failed expect sends panic")
        check("unlock" not in cmds, "panic already released our lease; do not unlock again")
        check("screenshot" not in cmds, "failure evidence must not capture a screenshot")
        check((fail_dir / "failure-state.json").is_file(), "failure evidence state")
        check((fail_dir / "failure-logs.json").is_file(), "failure evidence logs")

        # Missing path and non-numeric comparison fail immediately too.
        r, _, _ = run_scenario(
            "cli-assert-missing-" + pid_suffix,
            [{"expect": {"no.such.path": {"eq": 1}}}],
        )
        check(r.returncode == 1 and "actual missing" in r.stderr, f"missing path error: {r.stderr}")
        r, _, _ = run_scenario(
            "cli-assert-type-" + pid_suffix,
            [{"expect": {"stream.pip": {"gt": 0}}}],
        )
        check(r.returncode == 1 and "needs numeric values" in r.stderr, f"type error: {r.stderr}")

        # lease_busy must not panic or unlock another worker's lease or run any step.
        bridge.busy_lease = True
        before = len(bridge.requests)
        r, busy_dir, elapsed = run_scenario(
            "cli-lease-busy-" + pid_suffix,
            [{"wait_state": {"screen": "home"}}],
        )
        bridge.busy_lease = False
        check(r.returncode == 1, f"lease_busy exit code: {r.returncode} {r.stderr}")
        check("lease_busy" in r.stderr or "another worker holds" in r.stderr, f"lease_busy message: {r.stderr}")
        busy_cmds = [req["cmd"] for req in bridge.requests[before:]]
        check(busy_cmds == ["lock"], f"lease_busy must only fail the lock, got {busy_cmds}")
        busy_error = json.loads((busy_dir / "error.json").read_text(encoding="utf-8"))
        check(busy_error.get("code") == "lease_busy", f"lease_busy error.json: {busy_error}")
        check(elapsed < 2.0, f"lease_busy failure must be immediate, took {elapsed}")

        # log_contains/log_absent default to the baseline after lock, so pre-existing ring entries do not match.
        r, _, elapsed = run_scenario(
            "cli-log-stale-" + pid_suffix,
            [{"log_contains": "bridge ready"}],
        )
        check(r.returncode == 1, f"stale log_contains should fail: {r.returncode} {r.stderr}")
        check("log_contains failed" in r.stderr and elapsed < 2.0, f"stale log_contains: {r.stderr} {elapsed}")
        r, _, _ = run_scenario(
            "cli-log-absent-preexisting-" + pid_suffix,
            [{"log_absent": {"level": "error", "since": 0}}],
        )
        check(r.returncode == 1 and "network timeout" in r.stderr, f"explicit since log_absent: {r.stderr}")
        r, _, _ = run_scenario(
            "cli-log-absent-fresh-" + pid_suffix,
            [{"marker": "fresh-marker"}, {"log_absent": {"grep": "fresh-marker"}}],
        )
        check(r.returncode == 1 and "fresh-marker" in r.stderr, f"fresh log_absent failure: {r.stderr}")

        # log_contains fails immediately unless an explicit timeout is given.
        r, _, elapsed = run_scenario(
            "cli-log-contains-fail-" + pid_suffix,
            [{"log_contains": {"grep": "never-logged"}}],
        )
        check(r.returncode == 1, f"failed log_contains exit: {r.returncode} {r.stderr}")
        check("log_contains failed" in r.stderr and elapsed < 2.0, f"log_contains failure: {r.stderr} {elapsed}")
        r, _, elapsed = run_scenario(
            "cli-log-contains-timeout-" + pid_suffix,
            [{"log_contains": {"grep": "never-logged"}, "timeout": 0.25}],
        )
        check(r.returncode == 1 and 0.2 <= elapsed < 3.0, f"log_contains timeout bound: {r.stderr} {elapsed}")

        # A transient screenshot timeout is retried before recording a checkpoint.
        bridge.screenshot_failures = 1
        r, retry_dir, _ = run_scenario(
            "cli-screenshot-retry-" + pid_suffix,
            [{"screenshot": "retry-shot"}],
        )
        bridge.screenshot_failures = 0
        check(r.returncode == 0, f"screenshot retry scenario failed: {r.returncode} {r.stderr}")
        check((retry_dir / "retry-shot.png").is_file(), "screenshot retry must write PNG")
        check(not (retry_dir / "error.json").exists(), "screenshot retry must not fail scenario")

        # Assertion-only mode skips screenshots but keeps idle waits, assertions and state/log checkpoints.
        before = len(bridge.requests)
        r, fast_dir, _ = run_scenario(
            "cli-assert-only-" + pid_suffix,
            [
                {"wait_state": {"screen": "home"}},
                {"marker": "fast-entry"},
                {"expect": {"screen": "home", "stream.pip": {"eq": False}}},
                {"checkpoint": "cp-fast"},
                {"screenshot": "shot-fast"},
                {"log_contains": "fast-entry"},
                {"log_absent": {"level": "error"}},
            ],
            extra=("--no-screenshots",),
        )
        check(r.returncode == 0, f"assertion-only scenario failed: {r.returncode} {r.stderr}")
        fast_reqs = bridge.requests[before:]
        check(not any(req["cmd"] == "screenshot" for req in fast_reqs),
              "assertion-only mode must not send screenshot requests")
        cp = fast_dir / "checkpoints" / "cp-fast"
        check((cp / "state.json").is_file(), "assertion-only checkpoint state")
        check((cp / "logs.json").is_file(), "assertion-only checkpoint logs")
        check(not (cp / "screenshot.png").exists() and not (cp / "screenshot.json").exists(),
              "assertion-only checkpoint must not write screenshot artifacts")
        check(not (fast_dir / "shot-fast.png").exists() and not (fast_dir / "shot-fast.json").exists(),
              "assertion-only mode must skip screenshot steps")
        check(not (fast_dir / "error.json").exists(), "assertion-only scenario must pass")

        r, full_dir, _ = run_scenario(
            "cli-full-opt-in-" + pid_suffix,
            [{"checkpoint": "cp-full"}],
            extra=("--screenshots",),
        )
        check(r.returncode == 0, f"--screenshots scenario failed: {r.returncode} {r.stderr}")
        check((full_dir / "checkpoints" / "cp-full" / "screenshot.png").is_file(),
              "--screenshots must keep full checkpoint capture")

        # Assertion-only failure keeps state/log evidence without screenshot requests.
        before = len(bridge.requests)
        r, fast_fail_dir, elapsed = run_scenario(
            "cli-assert-only-fail-" + pid_suffix,
            [
                {"wait_state": {"screen": "home"}},
                {"checkpoint": "cp-before-fail"},
                {"expect": {"screen": "wrong"}},
            ],
            extra=("--assert-only",),
        )
        check(r.returncode == 1, f"assertion-only failure exit: {r.returncode} {r.stderr}")
        check("state assertion failed" in r.stderr and elapsed < 3.0, f"assertion-only failure: {r.stderr}")
        fail_cmds = [req["cmd"] for req in bridge.requests[before:]]
        check("screenshot" not in fail_cmds, "assertion-only failure must not request screenshots")
        check((fast_fail_dir / "error.json").is_file(), "assertion-only failure error.json")
        check((fast_fail_dir / "failure-state.json").is_file(), "assertion-only failure state evidence")
        check((fast_fail_dir / "failure-logs.json").is_file(), "assertion-only failure logs evidence")
        cp_before = fast_fail_dir / "checkpoints" / "cp-before-fail"
        check((cp_before / "state.json").is_file() and (cp_before / "logs.json").is_file(),
              "assertion-only checkpoint evidence before failure")
        check(not (cp_before / "screenshot.png").exists(),
              "assertion-only checkpoint before failure must not capture screenshot")

        # Scenario acts are paced and rate_limited retries preserve order with no lost actions.
        bridge.action_interval = 0.120
        bridge.last_action_at = None
        bridge.accepted_actions.clear()
        bridge.rate_limited_count = 0
        r, _, elapsed = run_scenario(
            "cli-act-pacing-" + pid_suffix,
            [{"act": "down"}, {"act": "down"}, {"act": "page_down"}, {"act": "back"}],
        )
        check(r.returncode == 0, f"paced scenario failed: {r.returncode} {r.stderr}")
        check(bridge.accepted_actions == [("down", None), ("down", None), ("page_down", None), ("back", None)],
              f"paced actions lost/reordered: {bridge.accepted_actions}")
        check(bridge.rate_limited_count == 0, f"pacing should avoid rate_limited, saw {bridge.rate_limited_count}")
        check(elapsed >= 0.30 and elapsed < 4.0, f"pacing timing: {elapsed}")
        bridge.last_action_at = None
        bridge.accepted_actions.clear()
        bridge.rate_limited_count = 0
        bridge.force_rate_limits = 1
        bridge.force_retry_ms = 10
        before_retry = len(bridge.requests)
        r, _, _ = run_scenario(
            "cli-act-retry-" + pid_suffix,
            [{"act": "right"}, {"act": "left"}],
        )
        bridge.action_interval = 0.0
        bridge.last_action_at = None
        bridge.force_rate_limits = 0
        bridge.force_retry_ms = None
        check(r.returncode == 0, f"rate_limited retry scenario failed: {r.returncode} {r.stderr}")
        check(bridge.accepted_actions == [("right", None), ("left", None)],
              f"rate_limited retry lost/reordered actions: {bridge.accepted_actions}")
        check(bridge.rate_limited_count == 1, f"expected one forced rate_limited, got {bridge.rate_limited_count}")
        retry_actions = [req.get("action") for req in bridge.requests[before_retry:] if req["cmd"] == "act"]
        check(retry_actions == ["right", "right", "left"],
              f"rate_limited must retry the same action before advancing: {retry_actions}")
        bridge.accepted_actions.clear()

        # --validate / --dry-run parse and validate without connecting to a bridge.
        validate_file = bridge.tmpdir / "validate-ok.json"
        validate_file.write_text(
            json.dumps(
                {
                    "name": "cli-validate-" + pid_suffix,
                    "description": "host check",
                    "live": False,
                    "steps": [
                        {"expect": {"screen": {"eq": "home"}, "stream.pip": {"exists": True}}},
                        {"log_contains": {"grep": "ready", "level": "info"}},
                        {"log_absent": {"tag": "ui", "grep": "fatal"}},
                    ],
                }
            ),
            encoding="utf-8",
        )
        before = len(bridge.requests)
        unreachable = bridge.tmpdir / "no-such.sock"
        r = run_cli(unreachable, "scenario", str(validate_file), "--validate")
        check(r.returncode == 0, f"validate failed: {r.stdout} {r.stderr}")
        payload = json.loads(r.stdout)
        check(payload["valid"] is True and payload["steps"] == 3, f"validate output: {payload}")
        r = run_cli(unreachable, "scenario", "--dry-run", str(validate_file))
        check(r.returncode == 0, f"dry-run alias failed: {r.stdout} {r.stderr}")
        check(len(bridge.requests) == before, "--validate must not connect to the bridge")

        def check_invalid_validate(body, needle):
            path = bridge.tmpdir / ("invalid-" + needle.replace(" ", "-") + ".json")
            path.write_text(json.dumps(body), encoding="utf-8")
            res = run_cli(unreachable, "scenario", str(path), "--validate")
            check(res.returncode == 2, f"invalid scenario {needle} exit: {res.returncode} {res.stderr}")
            check(needle in res.stderr, f"invalid scenario {needle} message: {res.stderr}")

        check_invalid_validate(
            {"name": "bad-op", "steps": [{"expect": {"screen": {"bogus": "home"}}}]},
            "unknown assertion operator",
        )
        check_invalid_validate(
            {"name": "bad-op-type", "steps": [{"expect": {"stream.pip": {"gt": "nope"}}}]},
            "needs a numeric value",
        )
        check_invalid_validate(
            {"name": "bad-log-absent", "steps": [{"log_absent": {"since": 0}}]},
            "needs at least one of grep",
        )
        check_invalid_validate(
            {"name": "bad-step", "steps": [{"wait_screen": "home", "bogus": 1}]},
            "unknown step fields",
        )
        check_invalid_validate(
            {"name": "bad-act", "steps": [{"act": "teleport"}]},
            "unknown action",
        )
        check_invalid_validate(
            {"name": "bad-pointer", "steps": [{"act": "pointer_click", "x": 1920, "y": 10}]},
            "pointer_click needs x in",
        )

        # Every bundled scenario must pass structural validation without a bridge.
        for bundled in sorted((NATIVE_APP / "tools" / "diagnostics" / "scenarios").glob("*.json")):
            res = run_cli(unreachable, "scenario", str(bundled), "--validate")
            check(res.returncode == 0, f"bundled scenario {bundled.name} invalid: {res.stderr}")
    finally:
        for out_dir in cleanup_dirs:
            shutil.rmtree(out_dir, ignore_errors=True)
        bridge.close()
    print(f"diagnostics CLI: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
