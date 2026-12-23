#!/usr/bin/env python3
"""Host-side helpers for the Beanjar E2E harness.

`relay` exposes the preview app's guest diagnostics Unix socket as a host Unix socket.
One persistent `podman exec ... beanjar shell tv1 -- python3|python2.7` process is kept open and
requests are forwarded as newline-delimited JSON, so polling costs one socket round trip
instead of spawning a guest shell per request. The relay stays local-only and forwards
only diagnostics protocol frames to the guest socket.
"""
import argparse
import io
import json
import os
import select
import signal
import socket
import subprocess
import sys
import tarfile
import time
from pathlib import Path

PREVIEW_APP_ID = "io.github.batjeciftci.openxcloud.preview"
PREVIEW_TITLE = "OpenXCloud Preview"
PREVIEW_DIAG_SOCKET = (
    "/media/developer/apps/usr/palm/applications/"
    + PREVIEW_APP_ID
    + "/conf/diagnostics.sock"
)

GUEST_RELAY_CODE = r'''
import socket, sys

try:
    stdin = sys.stdin.buffer
    stdout = sys.stdout.buffer
except AttributeError:
    stdin = sys.stdin
    stdout = sys.stdout

try:
    text_type = unicode
except NameError:
    text_type = str

path = sys.argv[1]


def write_line(payload):
    stdout.write(payload)
    stdout.flush()


def decode_text(value):
    if isinstance(value, bytes):
        return value.decode("utf-8", "replace")
    return value


def quote(value):
    text = decode_text(value)
    out = []
    for ch in text:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        else:
            out.append(ch)
    return text_type("").join(out)


def encode(text):
    if isinstance(text, bytes):
        return text
    return text.encode("utf-8")


def request_id(request):
    try:
        text = request.decode("utf-8")
    except Exception:
        return 1
    depth = 0
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            chars = []
            j = i + 1
            while j < n:
                c = text[j]
                if c == "\\" and j + 1 < n:
                    esc = text[j + 1]
                    chars.append({"n": "\n", "t": "\t", "r": "\r", "b": "\b", "f": "\f",
                                  '"': '"', "\\": "\\", "/": "/"}.get(esc, esc))
                    j += 2
                    continue
                if c == '"':
                    break
                chars.append(c)
                j += 1
            if j >= n:
                return 1
            if depth == 1 and text_type("").join(chars) == "id":
                k = j + 1
                while k < n and text[k] in " \t\r\n":
                    k += 1
                if k < n and text[k] == ":":
                    k += 1
                    while k < n and text[k] in " \t\r\n":
                        k += 1
                    start = k
                    if k < n and text[k] == "-":
                        k += 1
                    digits = k
                    while k < n and "0" <= text[k] <= "9":
                        k += 1
                    if k > digits:
                        try:
                            return int(text[start:k])
                        except Exception:
                            return 1
            i = j + 1
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        i += 1
    return 1


def error_text(exc):
    try:
        value = text_type(exc)
    except Exception:
        try:
            value = str(exc)
        except Exception:
            value = exc.__class__.__name__
    if not value:
        value = exc.__class__.__name__
    return decode_text(value)


def error_line(rid, code, message):
    payload = text_type('{"id":%d,"ok":false,"error":"%s","message":"%s"}') % (rid, quote(code), quote(message))
    return encode(payload) + b"\n"


while True:
    line = stdin.readline()
    if not line:
        break
    request = line.strip()
    if not request:
        continue
    rid = request_id(request)
    try:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(20)
        sock.connect(path)
        try:
            sock.sendall(request + b"\n")
            parts = []
            while True:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                parts.append(chunk)
                if b"\n" in chunk:
                    break
        finally:
            sock.close()
        buf = b"".join(parts)
        if b"\n" not in buf:
            raise RuntimeError("diagnostics socket closed without a response")
        write_line(buf.split(b"\n", 1)[0] + b"\n")
    except Exception as exc:
        write_line(error_line(rid, "relay_error", error_text(exc)))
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
        shell_select = (
            'for py in python3 python2.7 python2 python; do '
            'if command -v "$py" >/dev/null 2>&1; then exec "$py" -u -c "$1" "$2"; fi; '
            'done; echo "no python interpreter found (need python3 or python2.7)" >&2; exit 127'
        )
        cmd = [
            self.podman,
            "exec",
            "-i",
            self.container,
            "beanjar",
            "shell",
            "tv1",
            "--",
            "sh",
            "-c",
            shell_select,
            "sh",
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
    try:
        listener.bind(str(socket_path))
    except OSError as exc:
        listener.close()
        log(f"cannot bind host socket {socket_path}: {exc}")
        return 1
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




def validate_member_name(name):
    if not isinstance(name, str) or not name or "\x00" in name or name.startswith("/"):
        raise ValueError(f"unsafe tar member path: {name!r}")
    parts = []
    for part in name.split("/"):
        if part in ("", "."):
            continue
        if part == "..":
            raise ValueError(f"unsafe tar member path: {name!r}")
        parts.append(part)
    if not parts:
        raise ValueError(f"unsafe tar member path: {name!r}")
    return "/".join(parts)


def validate_tar_member(member):
    name = validate_member_name(member.name)
    if member.issym() or member.islnk():
        raise ValueError(f"archive link member is not allowed: {member.name!r}")
    return name


def read_ar_members(data):
    if not data.startswith(b"!<arch>\n"):
        raise ValueError("not an ar/IPK archive")
    pos = 8
    members = {}
    while pos + 60 <= len(data):
        header = data[pos : pos + 60]
        if header[58:60] != b"`\n":
            raise ValueError("malformed ar member header")
        name = header[:16].decode("ascii", "replace").strip().rstrip("/")
        try:
            size = int(header[48:58].decode("ascii").strip())
        except ValueError as exc:
            raise ValueError("invalid ar member size") from exc
        pos += 60
        if size < 0 or pos + size > len(data):
            raise ValueError(f"truncated ar member {name!r}")
        members[name] = data[pos : pos + size]
        pos += size + (size % 2)
    if not members:
        raise ValueError("empty ar archive")
    return members


def verify_preview_ipk(path):
    path = Path(path)
    if not path.is_file():
        raise ValueError(f"IPK not found: {path}")
    members = read_ar_members(path.read_bytes())
    for required in ("control.tar.gz", "data.tar.gz"):
        if required not in members:
            raise ValueError(f"missing {required}")
    try:
        with tarfile.open(fileobj=io.BytesIO(members["control.tar.gz"]), mode="r:gz") as tar:
            control_member = None
            for member in tar.getmembers():
                name = validate_tar_member(member)
                if member.isfile() and name == "control" and control_member is None:
                    control_member = member
            if control_member is None:
                raise ValueError("control file missing from control.tar.gz")
            control = tar.extractfile(control_member).read().decode("utf-8", "replace")
    except (tarfile.TarError, OSError) as exc:
        raise ValueError(f"invalid control.tar.gz: {exc}") from exc
    package = None
    control_version = None
    for line in control.splitlines():
        if line.startswith("Package:"):
            package = line.split(":", 1)[1].strip()
        elif line.startswith("Version:"):
            control_version = line.split(":", 1)[1].strip()
    if package != PREVIEW_APP_ID:
        raise ValueError(
            f"control Package is {package!r}, expected preview app id {PREVIEW_APP_ID!r}"
        )
    try:
        with tarfile.open(fileobj=io.BytesIO(members["data.tar.gz"]), mode="r:gz") as tar:
            files = {}
            app_roots = set()
            package_roots = set()
            for member in tar.getmembers():
                name = validate_tar_member(member)
                parts = name.split("/")
                if len(parts) >= 4 and parts[0] == "usr" and parts[1] == "palm":
                    if parts[2] == "applications":
                        app_roots.add(parts[3])
                    elif parts[2] == "packages":
                        package_roots.add(parts[3])
                if member.isfile():
                    files[name] = member
            if app_roots != {PREVIEW_APP_ID}:
                raise ValueError(
                    f"data archive application roots are {sorted(app_roots)}, "
                    f"expected only {PREVIEW_APP_ID!r}"
                )
            if package_roots != {PREVIEW_APP_ID}:
                raise ValueError(
                    f"data archive package roots are {sorted(package_roots)}, "
                    f"expected only {PREVIEW_APP_ID!r}"
                )
            appinfo_name = f"usr/palm/applications/{PREVIEW_APP_ID}/appinfo.json"
            packageinfo_name = f"usr/palm/packages/{PREVIEW_APP_ID}/packageinfo.json"
            if appinfo_name not in files:
                raise ValueError("appinfo.json missing from preview app payload")
            if packageinfo_name not in files:
                raise ValueError("packageinfo.json missing from preview package payload")
            appinfo_raw = tar.extractfile(files[appinfo_name]).read()
            packageinfo_raw = tar.extractfile(files[packageinfo_name]).read()
    except (tarfile.TarError, OSError) as exc:
        raise ValueError(f"invalid data.tar.gz: {exc}") from exc

    def parse_metadata_object(name, raw):
        try:
            value = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, ValueError) as exc:
            raise ValueError(f"{name} is not valid JSON: {exc}") from exc
        if not isinstance(value, dict):
            raise ValueError(f"{name} must be a JSON object")
        return value

    appinfo = parse_metadata_object("appinfo.json", appinfo_raw)
    packageinfo = parse_metadata_object("packageinfo.json", packageinfo_raw)
    if appinfo.get("id") != PREVIEW_APP_ID:
        raise ValueError(
            f"appinfo id is {appinfo.get('id')!r}, expected preview app id {PREVIEW_APP_ID!r}"
        )
    if appinfo.get("title") != PREVIEW_TITLE:
        raise ValueError(
            f"appinfo title is {appinfo.get('title')!r}, expected {PREVIEW_TITLE!r}"
        )
    if packageinfo.get("id") != PREVIEW_APP_ID or packageinfo.get("app") != PREVIEW_APP_ID:
        raise ValueError("packageinfo id/app does not match the preview app id")
    if packageinfo.get("loc_name") != PREVIEW_TITLE:
        raise ValueError("packageinfo title does not match the preview title")
    version = appinfo.get("version")
    if not isinstance(version, str) or not version:
        raise ValueError("appinfo version is missing")
    if packageinfo.get("version") != version or control_version != version:
        raise ValueError("appinfo, packageinfo and control versions do not match")
    return {"app_id": PREVIEW_APP_ID, "title": PREVIEW_TITLE, "version": version, "ipk": str(path)}


def cmd_verify_ipk(args):
    try:
        info = verify_preview_ipk(args.ipk)
    except (OSError, ValueError) as exc:
        print(f"e2e_beanjar: refusing IPK: {exc}", file=sys.stderr)
        return 2
    print(json.dumps(info, sort_keys=True))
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
    verify = sub.add_parser("verify-ipk", help="verify an IPK targets only the OpenXCloud Preview app")
    verify.add_argument("ipk")
    verify.set_defaults(func=cmd_verify_ipk)
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
