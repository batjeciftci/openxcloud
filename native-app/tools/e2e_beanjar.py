#!/usr/bin/env python3
"""Host-side helpers for the Beanjar E2E harness.

`relay` exposes the preview app's guest diagnostics Unix socket as a host Unix socket.
One persistent `podman exec ... beanjar shell tv1 -- python3` process is kept open and
requests are forwarded as newline-delimited JSON, so polling costs one socket round trip
instead of spawning a guest shell per request. The relay stays local-only and forwards
only diagnostics protocol frames to the guest socket.
"""
import argparse
import json
import os
import select
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

PREVIEW_APP_ID = "io.github.batjeciftci.openxcloud.preview"
PREVIEW_DIAG_SOCKET = (
    "/media/developer/apps/usr/palm/applications/"
    + PREVIEW_APP_ID
    + "/conf/diagnostics.sock"
)

GUEST_RELAY_CODE = r'''
import json, socket, sys
path = sys.argv[1]
inp = sys.stdin.buffer
out = sys.stdout.buffer
for line in inp:
    request = line.strip()
    if not request:
        continue
    rid = 1
    try:
        decoded = json.loads(request.decode("utf-8"))
        if isinstance(decoded, dict) and isinstance(decoded.get("id"), int):
            rid = decoded["id"]
    except Exception:
        pass
    try:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(20)
        sock.connect(path)
        try:
            sock.sendall(request + b"\n")
            buf = bytearray()
            while b"\n" not in buf:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                buf.extend(chunk)
        finally:
            sock.close()
        if b"\n" not in buf:
            raise RuntimeError("diagnostics socket closed without a response")
        out.write(bytes(buf).split(b"\n", 1)[0] + b"\n")
    except Exception as exc:
        message = str(exc) or exc.__class__.__name__
        response = {"id": rid, "ok": False, "error": "relay_error", "message": message}
        out.write(json.dumps(response, separators=(",", ":")).encode("utf-8") + b"\n")
    out.flush()
'''


def log(message):
    print(f"[e2e-relay] {message}", file=sys.stderr, flush=True)


def request_id(request):
    try:
        decoded = json.loads(request.decode("utf-8"))
        if isinstance(decoded, dict) and isinstance(decoded.get("id"), int):
            return decoded["id"]
    except Exception:
        pass
    return 1


def error_response(request, code, message):
    payload = {"id": request_id(request), "ok": False, "error": code, "message": message}
    return (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")


class GuestShell:
    """Persistent `podman exec -i ... beanjar shell` session speaking newline JSON."""

    def __init__(self, podman, container, guest_socket, response_timeout):
        self.podman = podman
        self.container = container
        self.guest_socket = guest_socket
        self.response_timeout = response_timeout
        self.child = None

    def spawn(self):
        cmd = [
            self.podman,
            "exec",
            "-i",
            self.container,
            "beanjar",
            "shell",
            "tv1",
            "--",
            "python3",
            "-u",
            "-c",
            GUEST_RELAY_CODE,
            self.guest_socket,
        ]
        log("starting persistent guest shell relay")
        try:
            self.child = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=sys.stderr,
                bufsize=0,
                start_new_session=True,
            )
        except OSError as exc:
            log(f"cannot start {self.podman}: {exc}")
            self.child = None
            return False
        return True

    def drop(self, reason=None):
        child = self.child
        self.child = None
        if child is None:
            return
        if reason:
            log(reason)
        try:
            if child.poll() is None:
                os.killpg(child.pid, signal.SIGTERM)
                try:
                    child.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    os.killpg(child.pid, signal.SIGKILL)
                    child.wait(timeout=2.0)
        except (OSError, subprocess.TimeoutExpired):
            pass
        for stream in (child.stdin, child.stdout):
            try:
                if stream is not None:
                    stream.close()
            except OSError:
                pass

    def forward(self, request):
        if self.child is None or self.child.poll() is not None:
            if self.child is not None:
                self.drop("guest shell exited; restarting on the next request")
            if not self.spawn():
                return error_response(request, "relay_error", "cannot start podman beanjar shell")
        child = self.child
        try:
            child.stdin.write(request + b"\n")
            child.stdin.flush()
        except OSError as exc:
            self.drop(f"guest shell write failed: {exc}")
            return error_response(request, "relay_error", "guest shell is not accepting requests")
        buf = bytearray()
        deadline = time.monotonic() + self.response_timeout
        fd = child.stdout.fileno()
        while b"\n" not in buf:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                self.drop("guest shell response timed out")
                return error_response(request, "relay_error", "guest shell response timed out")
            readable, _, _ = select.select([fd], [], [], remaining)
            if not readable:
                continue
            try:
                chunk = os.read(fd, 65536)
            except OSError as exc:
                self.drop(f"guest shell read failed: {exc}")
                return error_response(request, "relay_error", "guest shell read failed")
            if not chunk:
                self.drop("guest shell closed its output")
                return error_response(request, "relay_error", "guest shell exited without a response")
            buf.extend(chunk)
        return bytes(buf).split(b"\n", 1)[0] + b"\n"

    def shutdown(self):
        self.drop()


def serve(args):
    socket_path = Path(args.socket)
    socket_path.parent.mkdir(parents=True, exist_ok=True)
    if socket_path.exists():
        socket_path.unlink()
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    listener.bind(str(socket_path))
    os.chmod(socket_path, 0o600)
    listener.listen(8)
    listener.settimeout(0.2)
    relay = GuestShell(args.podman, args.container, args.guest_socket, args.response_timeout)

    def terminate(signum, frame):
        raise SystemExit(0)

    signal.signal(signal.SIGTERM, terminate)
    signal.signal(signal.SIGINT, terminate)
    try:
        relay.spawn()
        log(f"listening on {socket_path} -> guest {args.guest_socket}")
        while True:
            try:
                conn, _ = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                conn.settimeout(2.0)
                buf = bytearray()
                try:
                    while b"\n" not in buf:
                        chunk = conn.recv(65536)
                        if not chunk:
                            break
                        buf.extend(chunk)
                except OSError:
                    continue
                if b"\n" not in buf:
                    continue
                request = bytes(buf).split(b"\n", 1)[0]
                response = relay.forward(request)
                try:
                    conn.sendall(response)
                except OSError:
                    pass
    finally:
        relay.shutdown()
        try:
            listener.close()
        except OSError:
            pass
        try:
            socket_path.unlink()
        except OSError:
            pass
    return 0


def build_parser():
    parser = argparse.ArgumentParser(description="OpenXCloud Beanjar E2E host helper")
    sub = parser.add_subparsers(dest="command", required=True)
    relay = sub.add_parser("relay", help="relay the guest diagnostics socket to a host Unix socket")
    relay.add_argument("--container", required=True, help="running Beanjar TV Podman container")
    relay.add_argument("--socket", required=True, help="host Unix socket path (under .local/)")
    relay.add_argument("--guest-socket", default=PREVIEW_DIAG_SOCKET)
    relay.add_argument("--podman", default="podman")
    relay.add_argument("--response-timeout", type=float, default=25.0)
    relay.set_defaults(func=serve)
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
