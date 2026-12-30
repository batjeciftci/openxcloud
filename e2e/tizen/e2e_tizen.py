#!/usr/bin/env python3
"""Deterministic containerized Samsung Tizen WASM E2E runner.

Unpacks a signed OpenXCloud .wgt archive, serves it over 127.0.0.1 with strict
COOP/COEP headers for SharedArrayBuffer/Emscripten pthreads, launches headless
Chromium with SwiftShader WebGL via raw stdlib WebSocket CDP, injects a
non-invasive Tizen TV API shim, and verifies both debug and release-gating
behavior against the live compiled xcloud-tizen.wasm binary.
"""
import argparse
import base64
import hashlib
import http.client
import http.server
import ipaddress
import json
import math
import os
import shutil
import signal
import socket
import ssl
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path

REQUIRED_WGT_MEMBERS = (
    "config.xml",
    "index.html",
    "platform.js",
    "xcloud-tizen.wasm",
    "xcloud-tizen.js",
    "xcloud-tizen.data",
    "xcloud-tizen.worker.js",
    "author-signature.xml",
    "signature1.xml",
)

MANDATORY_TIZEN_KEYS = (
    "Return",
    "Exit",
    "Up",
    "Down",
    "Left",
    "Right",
    "Enter",
)

OPTIONAL_TIZEN_KEYS = (
    "ColorF0Red",
    "ColorF1Green",
    "ColorF2Yellow",
    "ColorF3Blue",
    "MediaPlayPause",
    "MediaPlay",
    "MediaPause",
    "MediaStop",
    "Info",
)

DEFAULT_VERSIONS = ("5.5", "6.5")

MIME_TYPES = {
    ".wasm": "application/wasm",
    ".js": "application/javascript",
    ".mjs": "application/javascript",
    ".html": "text/html; charset=utf-8",
    ".htm": "text/html; charset=utf-8",
    ".xml": "application/xml",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".svg": "image/svg+xml",
    ".txt": "text/plain; charset=utf-8",
    ".md": "text/plain; charset=utf-8",
    ".data": "application/octet-stream",
    ".mem": "application/octet-stream",
}

WASM_ABORT_MARKERS = (
    "Aborted(",
    "WebAssembly.RuntimeError",
    "wasm trap",
    "RuntimeError: unreachable",
    "RuntimeError: memory access out of bounds",
    "Cannot enlarge memory",
)

WIDGET_NS = "http://www.w3.org/ns/widgets"
TIZEN_NS = "http://tizen.org/ns/widgets"

MAX_HTTP_RESPONSE_BYTES = 16 * 1024 * 1024
MAX_PROXY_REQUEST_BYTES = 2 * 1024 * 1024
MAX_PROXY_REDIRECTS = 5
MAX_SEED_FILE_BYTES = 4 * 1024 * 1024

SEED_ALLOWED_FILES = (
    "tokens.json",
    "settings.json",
    "cache/startup.json",
    "cache/startup-avatar.bin",
)

ALLOWED_PROXY_DOMAIN_SUFFIXES = (
    "microsoftonline.com",
    "live.com",
    "xboxlive.com",
    "xbox.com",
    "microsoft.com",
    "xboxservices.com",
    "msftauth.net",
    "akamaized.net",
)

ALLOWED_PROXY_EXACT_HOSTS = frozenset((
    "store-images.s-microsoft.com",
    "images-eds-ssl.xboxlive.com",
    "github.com",
    "raw.githubusercontent.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
))

PROXY_HOP_BY_HOP_HEADERS = frozenset((
    "host",
    "connection",
    "keep-alive",
    "transfer-encoding",
    "te",
    "trailer",
    "upgrade",
    "content-length",
    "proxy-authorization",
    "proxy-authenticate",
    "accept-encoding",
))


def is_allowed_proxy_host(hostname):
    """Return True iff hostname matches the strict Microsoft/Xbox/GitHub allowlist."""
    if not isinstance(hostname, str):
        return False
    host = hostname.strip().lower().rstrip(".")
    if not host or any(ord(c) <= 0x20 or ord(c) >= 0x7F for c in host):
        return False
    if host == "localhost" or host.endswith(".localhost"):
        return False
    try:
        ipaddress.ip_address(host)
        return False
    except ValueError:
        pass
    if host in ALLOWED_PROXY_EXACT_HOSTS:
        return True
    for suffix in ALLOWED_PROXY_DOMAIN_SUFFIXES:
        if host == suffix or host.endswith("." + suffix):
            return True
    return False


def _is_public_ip(addr_str):
    try:
        ip = ipaddress.ip_address(addr_str)
    except ValueError:
        return False
    if ip.is_private or ip.is_loopback or ip.is_link_local or ip.is_multicast:
        return False
    if ip.is_reserved or ip.is_unspecified:
        return False
    return bool(ip.is_global)


def validate_proxy_url(url, resolve_fn=None):
    """Validate proxy target URL against scheme, port, allowlist, and SSRF IP rules.

    Returns (parsed_url, host, port, resolved_ips) or raises ValueError.
    """
    if not isinstance(url, str) or not url or any(ord(c) < 0x20 or ord(c) == 0x7F for c in url):
        raise ValueError("invalid proxy URL")
    parsed = urllib.parse.urlsplit(url)
    if parsed.scheme.lower() != "https":
        raise ValueError("only https scheme is allowed")
    if parsed.username is not None or parsed.password is not None or "@" in parsed.netloc:
        raise ValueError("userinfo is not allowed in proxy URL")
    host = (parsed.hostname or "").strip().lower().rstrip(".")
    try:
        port = parsed.port if parsed.port is not None else 443
    except ValueError as exc:
        raise ValueError("invalid proxy URL port") from exc
    if port != 443:
        raise ValueError("only port 443 is allowed")
    if not is_allowed_proxy_host(host):
        raise ValueError("host not in proxy allowlist")
    resolver = resolve_fn if resolve_fn is not None else socket.getaddrinfo
    try:
        infos = resolver(host, port, type=socket.SOCK_STREAM)
    except OSError as exc:
        raise ValueError("DNS resolution failed") from exc
    if not infos:
        raise ValueError("DNS resolution returned no addresses")
    addrs = []
    for info in infos:
        sockaddr = info[4]
        addr = sockaddr[0]
        if not _is_public_ip(addr):
            raise ValueError("non-public IP blocked")
        if addr not in addrs:
            addrs.append(addr)
    if not addrs:
        raise ValueError("no valid public IP resolved")
    return parsed, host, port, addrs


class _PinnedHTTPSConnection(http.client.HTTPSConnection):
    """HTTPSConnection pinned to a pre-validated IP while preserving TLS SNI/hostname checks."""

    def __init__(self, target_host, target_ip, port=443, timeout=30.0, context=None):
        super().__init__(target_host, port=port, timeout=timeout, context=context)
        self._target_host = target_host
        self._target_ip = target_ip

    def connect(self):
        sock = socket.create_connection((self._target_ip, self.port), self.timeout, self.source_address)
        self.sock = self._context.wrap_socket(sock, server_hostname=self._target_host)


def _read_bounded_http_response(resp, max_bytes=MAX_HTTP_RESPONSE_BYTES):
    chunks = []
    total = 0
    while True:
        chunk = resp.read(65536)
        if not chunk:
            break
        total += len(chunk)
        if total > max_bytes:
            raise ValueError("upstream response body exceeds 16 MiB limit")
        chunks.append(chunk)
    return b"".join(chunks)


def _decode_content_encoding(data, encoding, max_bytes=MAX_HTTP_RESPONSE_BYTES):
    enc = (encoding or "").strip().lower()
    if not enc or enc == "identity":
        if len(data) > max_bytes:
            raise ValueError("response body exceeds 16 MiB limit")
        return data
    if enc == "gzip":
        decompressor = zlib.decompressobj(16 + zlib.MAX_WBITS)
    elif enc == "deflate":
        decompressor = zlib.decompressobj(zlib.MAX_WBITS)
    else:
        return data

    def _run_stream(decomp):
        chunks = []
        total = 0
        pos = 0
        step = 65536
        while pos < len(data):
            piece = data[pos : pos + step]
            pos += step
            remaining = max_bytes - total
            out = decomp.decompress(piece, remaining + 1)
            total += len(out)
            if total > max_bytes:
                raise ValueError("decompressed response body exceeds 16 MiB limit")
            if out:
                chunks.append(out)
            while decomp.unconsumed_tail:
                remaining = max_bytes - total
                out = decomp.decompress(decomp.unconsumed_tail, remaining + 1)
                total += len(out)
                if total > max_bytes:
                    raise ValueError("decompressed response body exceeds 16 MiB limit")
                if out:
                    chunks.append(out)
        flushed = decomp.flush()
        total += len(flushed)
        if total > max_bytes:
            raise ValueError("decompressed response body exceeds 16 MiB limit")
        if flushed:
            chunks.append(flushed)
        return b"".join(chunks)

    if enc == "deflate":
        try:
            return _run_stream(decompressor)
        except zlib.error:
            return _run_stream(zlib.decompressobj(-zlib.MAX_WBITS))
    return _run_stream(decompressor)


def forward_proxy_request(method, url, headers, body, timeout=30.0, resolve_fn=None):
    """Forward a validated HTTPS request with manual redirect validation and SSRF protection.

    Returns (status_code, body_bytes). Raises ValueError on policy block, RuntimeError on network error.
    """
    cur_method = str(method or "GET").upper()
    if cur_method not in ("GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS"):
        raise ValueError("unsupported HTTP method")
    cur_url = url
    cur_body = body
    cur_headers = {}
    if isinstance(headers, dict):
        for k, v in headers.items():
            ks = str(k)
            if ks.lower() not in PROXY_HOP_BY_HOP_HEADERS:
                cur_headers[ks] = str(v)
    cur_headers["Accept-Encoding"] = "identity"

    ssl_ctx = ssl.create_default_context()
    for _ in range(MAX_PROXY_REDIRECTS + 1):
        parsed, host, port, addrs = validate_proxy_url(cur_url, resolve_fn=resolve_fn)
        path = parsed.path or "/"
        if parsed.query:
            path += "?" + parsed.query
        send_body = cur_body if cur_method not in ("GET", "HEAD") and cur_body else None
        conn = _PinnedHTTPSConnection(host, addrs[0], port=port, timeout=timeout, context=ssl_ctx)
        try:
            conn.request(cur_method, path, body=send_body, headers=cur_headers)
            resp = conn.getresponse()
            status = resp.status
            if status in (301, 302, 303, 307, 308):
                location = resp.getheader("Location")
                if not location:
                    return status, b""
                next_url = urllib.parse.urljoin(cur_url, location)
                if status == 303 or (status in (301, 302) and cur_method == "POST"):
                    cur_method = "GET"
                    cur_body = b""
                    cur_headers = {k: v for k, v in cur_headers.items() if k.lower() != "content-type"}
                next_host = (urllib.parse.urlsplit(next_url).hostname or "").strip().lower().rstrip(".")
                if next_host != host:
                    cur_headers = {k: v for k, v in cur_headers.items() if k.lower() != "authorization"}
                cur_url = next_url
                continue
            raw = _read_bounded_http_response(resp, MAX_HTTP_RESPONSE_BYTES)
            decoded = _decode_content_encoding(raw, resp.getheader("Content-Encoding"))
            return status, decoded
        except ValueError:
            raise
        except (OSError, http.client.HTTPException, ssl.SSLError, zlib.error) as exc:
            raise RuntimeError(f"upstream request failed: {type(exc).__name__}") from exc
        finally:
            conn.close()
    raise ValueError("too many redirects")


def load_seed_conf(seed_dir):
    """Validate and load allowlisted /conf seed files without logging their contents."""
    root = Path(seed_dir)
    if not root.is_dir():
        raise ValueError(f"seed directory not found: {root}")
    root_resolved = root.resolve()
    entries = []
    for rel in SEED_ALLOWED_FILES:
        candidate = root / rel
        if not candidate.exists() and not candidate.is_symlink():
            continue
        if candidate.is_symlink():
            raise ValueError(f"seed file must not be a symlink: {rel}")
        # Also reject symlinked parent directories such as cache/.
        parent = candidate.parent
        while parent != root and parent != parent.parent:
            if parent.is_symlink():
                raise ValueError(f"seed parent directory must not be a symlink: {rel}")
            parent = parent.parent
        resolved = candidate.resolve()
        if root_resolved not in resolved.parents:
            raise ValueError(f"seed file escapes seed directory: {rel}")
        st = resolved.lstat()
        if not stat.S_ISREG(st.st_mode):
            raise ValueError(f"seed file must be a regular file: {rel}")
        if st.st_size > MAX_SEED_FILE_BYTES:
            raise ValueError(f"seed file exceeds size limit: {rel}")
        data = resolved.read_bytes()
        if rel.endswith(".json"):
            try:
                parsed = json.loads(data.decode("utf-8"))
            except (UnicodeDecodeError, ValueError) as exc:
                raise ValueError(f"invalid JSON in seed file: {rel}") from exc
            if not isinstance(parsed, dict):
                raise ValueError(f"seed JSON file must be an object: {rel}")
        entries.append({
            "path": rel,
            "b64": base64.b64encode(data).decode("ascii"),
        })
    return entries


def build_debug_bootstrap_js(seed_entries=None, proxy_url=None):
    """Build debug-only bootstrap JS injected before document scripts (never used in release mode)."""
    parts = ["(function () {", "  'use strict';"]
    if seed_entries:
        parts.append("  window.__xcSeedFiles = " + json.dumps(seed_entries, separators=(",", ":")) + ";")
    if proxy_url:
        parts.append("  window.__xcHttpProxy = " + json.dumps(str(proxy_url)) + ";")
    parts.append("})();")
    return "\n".join(parts) + "\n"


def validate_zip_member_name(name):
    """Validate a zip entry name against path traversal and unsafe forms."""
    if not isinstance(name, str) or not name or "\x00" in name:
        raise ValueError(f"unsafe zip member path: {name!r}")
    if name.startswith("/") or name.startswith("\\") or "\\" in name:
        raise ValueError(f"unsafe zip member path: {name!r}")
    if len(name) >= 2 and name[1] == ":" and name[0].isalpha():
        raise ValueError(f"unsafe zip member path: {name!r}")
    parts = []
    for part in name.split("/"):
        if part in ("", "."):
            continue
        if part == "..":
            raise ValueError(f"unsafe zip member path: {name!r}")
        parts.append(part)
    if not parts:
        raise ValueError(f"unsafe zip member path: {name!r}")
    return "/".join(parts)


def is_unsafe_zip_mode(info):
    ftype = stat.S_IFMT(info.external_attr >> 16)
    return ftype != 0 and ftype not in (stat.S_IFREG, stat.S_IFDIR)


def parse_config_xml(xml_bytes):
    root = ET.fromstring(xml_bytes)
    if root.tag != f"{{{WIDGET_NS}}}widget":
        raise ValueError(f"unexpected config.xml root tag: {root.tag!r}")
    app = root.find(f"{{{TIZEN_NS}}}application")
    if app is None:
        raise ValueError("config.xml missing tizen:application")
    return {
        "widget_id": root.attrib.get("id", ""),
        "version": root.attrib.get("version", ""),
        "package_id": app.attrib.get("package", ""),
        "app_id": app.attrib.get("id", ""),
        "required_version": app.attrib.get("required_version", ""),
    }


def validate_wgt(wgt_path):
    """Validate zip safety, required WGT members, and config.xml metadata."""
    path = Path(wgt_path)
    if not path.is_file():
        raise ValueError(f"WGT not found: {path}")
    try:
        with zipfile.ZipFile(path, "r") as zf:
            infos = zf.infolist()
            if not infos:
                raise ValueError("WGT archive is empty")
            files = {}
            for info in infos:
                if is_unsafe_zip_mode(info):
                    ftype = stat.S_IFMT(info.external_attr >> 16)
                    kind = "symlink" if ftype == stat.S_IFLNK else "special file"
                    raise ValueError(f"archive {kind} member is not allowed: {info.filename!r}")
                if info.is_dir():
                    raw = info.filename.rstrip("/")
                    if raw:
                        validate_zip_member_name(raw)
                    continue
                norm = validate_zip_member_name(info.filename)
                if norm in files:
                    raise ValueError(f"duplicate archive member: {norm!r}")
                files[norm] = info
            missing = [m for m in REQUIRED_WGT_MEMBERS if m not in files]
            if missing:
                raise ValueError(f"missing required WGT member(s): {', '.join(missing)}")
            config_meta = parse_config_xml(zf.read(files["config.xml"]))
            return {
                "path": str(path.resolve()),
                "size": path.stat().st_size,
                "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                "member_count": len(files),
                "config": config_meta,
            }
    except zipfile.BadZipFile as exc:
        raise ValueError(f"invalid WGT zip archive: {exc}") from exc
    except ET.ParseError as exc:
        raise ValueError(f"invalid config.xml in WGT: {exc}") from exc


def extract_wgt(wgt_path, dest_dir):
    """Validate and safely unpack a WGT archive into dest_dir."""
    meta = validate_wgt(wgt_path)
    root = Path(dest_dir).resolve()
    root.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(wgt_path, "r") as zf:
        for info in zf.infolist():
            if info.is_dir() or is_unsafe_zip_mode(info):
                continue
            rel = validate_zip_member_name(info.filename)
            target = (root / rel).resolve()
            if root not in target.parents:
                raise ValueError(f"zip member escapes target directory: {info.filename!r}")
            target.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(info, "r") as src, open(target, "wb") as dst:
                shutil.copyfileobj(src, dst)
    return meta


def find_default_wgt(dist_dir):
    dist = Path(dist_dir)
    if not dist.is_dir():
        return None
    candidates = sorted(
        dist.glob("OpenXCloud_*_tizen.wgt"),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    return candidates[0] if candidates else None


class _WidgetRequestHandler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, directory=None, proxy_state=None, mock_handler=None, **kwargs):
        self._proxy_state = proxy_state
        self._mock_handler = mock_handler
        super().__init__(*args, directory=directory, **kwargs)

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def _send_json_error(self, http_status, message):
        payload = json.dumps({"error": str(message)}).encode("utf-8")
        self.send_response(http_status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_POST(self):
        path = urllib.parse.urlsplit(self.path).path
        is_mock = (path == "/__xc_mock_proxy" and self._mock_handler is not None)
        is_live = (path == "/__xc_proxy" and self._proxy_state is not None)
        if not is_mock and not is_live:
            self._send_json_error(404, "not found")
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json_error(400, "invalid content length")
            return
        if length < 0 or length > MAX_PROXY_REQUEST_BYTES:
            self._send_json_error(413, "proxy request too large")
            return
        raw_body = self.rfile.read(length) if length > 0 else b"{}"
        try:
            req = json.loads(raw_body.decode("utf-8"))
        except (UnicodeDecodeError, ValueError):
            self._send_json_error(400, "invalid proxy JSON")
            return
        if not isinstance(req, dict):
            self._send_json_error(400, "invalid proxy request")
            return
        method = req.get("method", "GET")
        url = req.get("url", "")
        headers = req.get("headers") or {}
        body_b64 = req.get("body_b64") or ""
        try:
            body_bytes = base64.b64decode(body_b64, validate=True) if body_b64 else b""
        except (ValueError, TypeError):
            self._send_json_error(400, "invalid body_b64")
            return
        if is_mock:
            try:
                upstream_status, resp_bytes = self._mock_handler(method, url, headers, body_bytes)
            except Exception as exc:
                self._send_json_error(502, str(exc))
                return
        else:
            self._proxy_state.inc_requests()
            try:
                upstream_status, resp_bytes = forward_proxy_request(method, url, headers, body_bytes)
            except ValueError as exc:
                self._proxy_state.inc_blocked()
                self._send_json_error(403, str(exc))
                return
            except RuntimeError as exc:
                self._send_json_error(502, str(exc))
                return
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("X-XC-Status", str(upstream_status))
            self.send_header("Content-Length", str(len(resp_bytes)))
            self.end_headers()
            if resp_bytes:
                self.wfile.write(resp_bytes)
        except (BrokenPipeError, ConnectionResetError):
            return

    def guess_type(self, path):
        suffix = Path(path.split("?", 1)[0].split("#", 1)[0]).suffix.lower()
        if suffix in MIME_TYPES:
            return MIME_TYPES[suffix]
        return super().guess_type(path)

    def log_message(self, format, *args):
        return


class _ProxyState:
    def __init__(self):
        self._lock = threading.Lock()
        self.requests = 0
        self.blocked = 0

    def inc_requests(self):
        with self._lock:
            self.requests += 1

    def inc_blocked(self):
        with self._lock:
            self.blocked += 1

    def snapshot(self):
        with self._lock:
            return {"requests": self.requests, "blocked": self.blocked}


class WidgetServer:
    """Local 127.0.0.1 HTTP server with strict COOP/COEP headers for WASM pthreads."""

    def __init__(self, directory, port=0, live_auth=False, mock_handler=None):
        self.directory = str(Path(directory).resolve())
        self.requested_port = port
        self.live_auth = bool(live_auth)
        self.mock_handler = mock_handler
        self.proxy_state = _ProxyState() if self.live_auth else None
        self._server = None
        self._thread = None
        self.port = None

    @property
    def base_url(self):
        return f"http://127.0.0.1:{self.port}"

    @property
    def proxy_url(self):
        return "/__xc_proxy" if self.live_auth else None

    @property
    def mock_proxy_url(self):
        return "/__xc_mock_proxy" if self.mock_handler is not None else None

    def start(self):
        directory = self.directory
        proxy_state = self.proxy_state
        mock_handler = self.mock_handler

        def handler(*args, **kwargs):
            return _WidgetRequestHandler(
                *args, directory=directory, proxy_state=proxy_state, mock_handler=mock_handler, **kwargs
            )

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", self.requested_port), handler)
        self.port = self._server.server_address[1]
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
        self._thread.start()
        return self

    def stop(self):
        if self._server is not None:
            self._server.shutdown()
            self._server.server_close()
            self._server = None
        if self._thread is not None:
            self._thread.join(timeout=3.0)
            self._thread = None

    def __enter__(self):
        return self.start()

    def __exit__(self, exc_type, exc, tb):
        self.stop()


def build_tizen_shim_js(tizen_version):
    """Build the Tizen TV API shim injected via Page.addScriptToEvaluateOnNewDocument."""
    ver_json = json.dumps(str(tizen_version))
    mandatory_json = json.dumps(list(MANDATORY_TIZEN_KEYS))
    return f"""(function () {{
    'use strict';
    var tizenVersion = {ver_json};
    var mandatoryList = {mandatory_json};
    var mandatorySet = Object.create(null);
    for (var i = 0; i < mandatoryList.length; i++) {{
        mandatorySet[mandatoryList[i]] = true;
    }}

    var state = {{
        tizenVersion: tizenVersion,
        mandatoryKeys: mandatoryList.slice(),
        registeredKeys: [],
        batchCalls: [],
        singleCalls: [],
        rejectedKeys: [],
        exitCalls: [],
        emssViolations: []
    }};

    function makeInvalidValuesError(key) {{
        var err = new Error('InvalidValuesError: mandatory key cannot be registered: ' + key);
        err.name = 'InvalidValuesError';
        return err;
    }}

    function addRegistered(key) {{
        if (state.registeredKeys.indexOf(key) < 0) {{
            state.registeredKeys.push(key);
        }}
    }}

    var tvinputdevice = {{
        registerKeyBatch: function (keys) {{
            var list = Array.isArray(keys) ? keys.slice() : [];
            state.batchCalls.push(list);
            for (var j = 0; j < list.length; j++) {{
                if (mandatorySet[list[j]]) {{
                    state.rejectedKeys.push(String(list[j]));
                    throw makeInvalidValuesError(list[j]);
                }}
            }}
            for (var k = 0; k < list.length; k++) {{
                addRegistered(String(list[k]));
            }}
        }},
        registerKey: function (key) {{
            var name = String(key);
            state.singleCalls.push(name);
            if (mandatorySet[name]) {{
                state.rejectedKeys.push(name);
                throw makeInvalidValuesError(name);
            }}
            addRegistered(name);
        }},
        getSupportedKeys: function () {{
            return [];
        }}
    }};

    var systeminfo = {{
        getCapability: function (uri) {{
            if (uri === 'http://tizen.org/feature/platform.version') {{
                return tizenVersion;
            }}
            return undefined;
        }}
    }};

    var application = {{
        getCurrentApplication: function () {{
            return {{
                exit: function () {{
                    state.exitCalls.push(Date.now());
                }},
                appInfo: {{
                    id: 'OpenXCloud.OpenXCloud',
                    packageId: 'OpenXCloud'
                }}
            }};
        }}
    }};

    window.__xcTizenShim = state;
    window.tizen = {{
        tvinputdevice: tvinputdevice,
        systeminfo: systeminfo,
        application: application
    }};
    window.webapis = {{
        productinfo: {{
            getVersion: function () {{
                return tizenVersion;
            }}
        }}
    }};

    function recordEmssViolation(code, detail) {{
        state.emssViolations.push({{ code: String(code), detail: String(detail || ''), ts: Date.now() }});
    }}

    function makeEmssError(name, message) {{
        var err = new Error(message);
        err.name = name;
        return err;
    }}

    var nextTrackId = 1;
    var trackById = Object.create(null);
    var urlToSource = Object.create(null);
    var activeAttachedSource = null;

    function MockElementaryMediaTrack(source, kind, trackId) {{
        this._source = source || null;
        this._kind = kind || 'video';
        this.trackId = (typeof trackId === 'number') ? trackId : (nextTrackId++);
        this._open = false;
        this._closed = false;
        this._sessionId = 0;
        this._listeners = Object.create(null);
        trackById[this.trackId] = this;
    }}
    Object.defineProperty(MockElementaryMediaTrack.prototype, 'sessionId', {{
        get: function () {{ return this._sessionId; }},
        configurable: true
    }});
    Object.defineProperty(MockElementaryMediaTrack.prototype, 'isOpen', {{
        get: function () {{ return this._open === true && !this._closed; }},
        configurable: true
    }});
    MockElementaryMediaTrack.prototype.addEventListener = function (type, cb) {{
        if (!this._listeners[type]) this._listeners[type] = [];
        this._listeners[type].push(cb);
    }};
    MockElementaryMediaTrack.prototype.removeEventListener = function (type, cb) {{
        var list = this._listeners[type];
        if (!list) return;
        var idx = list.indexOf(cb);
        if (idx >= 0) list.splice(idx, 1);
    }};
    MockElementaryMediaTrack.prototype._appendPacketImpl = function (methodName) {{
        if (!this._open || this._closed || !this._source || this._source.readyState !== 'open') {{
            var code = this._closed ? 'append_after_close' : 'append_before_open';
            recordEmssViolation(
                code,
                methodName + ' on ' + this._kind + ' track open=' + this._open +
                ' closed=' + this._closed + ' sourceState=' + (this._source ? this._source.readyState : 'none')
            );
            throw makeEmssError('AppendInvalidTrackStateError', 'Append failed: invalid track state');
        }}
    }};
    MockElementaryMediaTrack.prototype.appendPacket = function () {{
        return this._appendPacketImpl('appendPacket');
    }};
    MockElementaryMediaTrack.prototype.appendPacketAsync = function () {{
        return this._appendPacketImpl('appendPacketAsync');
    }};

    function MockElementaryMediaStreamSource(latencyMode, renderingMode) {{
        if (activeAttachedSource !== null && activeAttachedSource !== this) {{
            recordEmssViolation(
                'source_constructed_while_previous_attached',
                'new ElementaryMediaStreamSource constructed while previous source was never detached via SetSrc(nullptr)'
            );
        }}
        this.latencyMode = latencyMode;
        this.renderingMode = renderingMode;
        this.readyState = 'detached';
        this._mediaElement = null;
        this._tracks = [];
        this._listeners = Object.create(null);
    }}
    MockElementaryMediaStreamSource.prototype.addEventListener = function (type, cb) {{
        if (!this._listeners[type]) this._listeners[type] = [];
        this._listeners[type].push(cb);
    }};
    MockElementaryMediaStreamSource.prototype.removeEventListener = function (type, cb) {{
        var list = this._listeners[type];
        if (!list) return;
        var idx = list.indexOf(cb);
        if (idx >= 0) list.splice(idx, 1);
    }};
    MockElementaryMediaStreamSource.prototype._addTypedTrack = function (kind) {{
        if (this.readyState !== 'closed') {{
            recordEmssViolation('add_track_invalid_state', 'addTrack(' + kind + ') in readyState=' + this.readyState);
            throw makeEmssError('SourceMustBeClosedError', "Adding new tracks is allowed only in 'closed' state");
        }}
        var track = new MockElementaryMediaTrack(this, kind, nextTrackId++);
        this._tracks.push(track);
        return track;
    }};
    MockElementaryMediaStreamSource.prototype.addTrack = function (cfg) {{
        var kind = (cfg && cfg.kind) ? String(cfg.kind) : 'video';
        return this._addTypedTrack(kind);
    }};
    MockElementaryMediaStreamSource.prototype.addVideoTrack = function () {{
        return this._addTypedTrack('video');
    }};
    MockElementaryMediaStreamSource.prototype.addAudioTrack = function () {{
        return this._addTypedTrack('audio');
    }};
    MockElementaryMediaStreamSource.prototype.removeTrack = function (track) {{
        if (this.readyState !== 'closed') {{
            recordEmssViolation('remove_track_invalid_state', 'removeTrack in readyState=' + this.readyState);
            throw makeEmssError('SourceMustBeClosedError', "Removing tracks is allowed only in 'closed' state");
        }}
        var idx = this._tracks.indexOf(track);
        if (idx >= 0) {{
            this._tracks.splice(idx, 1);
            track._closed = true;
            track._open = false;
            delete trackById[track.trackId];
        }}
    }};
    MockElementaryMediaStreamSource.prototype.open = function (done) {{
        if (this.readyState !== 'closed') {{
            recordEmssViolation('open_invalid_state', 'EMSS open() in readyState=' + this.readyState);
            var openErr = makeEmssError('InvalidStateError', 'Cannot open source in readyState=' + this.readyState);
            if (typeof done === 'function') throw openErr;
            return Promise.reject(openErr);
        }}
        this.readyState = 'open';
        for (var i = 0; i < this._tracks.length; i++) {{
            this._tracks[i]._open = true;
            this._tracks[i]._closed = false;
        }}
        if (typeof done === 'function') {{
            done();
            return;
        }}
        return Promise.resolve();
    }};
    MockElementaryMediaStreamSource.prototype.close = function (done) {{
        if (this._mediaElement && this._mediaElement._emssPaused === false) {{
            recordEmssViolation(
                'close_while_playing',
                'EMSS close() called while media element is playing without prior pause()'
            );
            var err = makeEmssError('InvalidStateError', 'Cannot close source while media element is playing');
            if (typeof done === 'function') throw err;
            return Promise.reject(err);
        }}
        this.readyState = 'closed';
        for (var i = 0; i < this._tracks.length; i++) {{
            this._tracks[i]._open = false;
            this._tracks[i]._closed = true;
        }}
        if (typeof done === 'function') {{
            done();
            return;
        }}
        return Promise.resolve();
    }};
    MockElementaryMediaStreamSource.prototype.destroy = function () {{
        for (var i = 0; i < this._tracks.length; i++) {{
            this._tracks[i]._open = false;
            this._tracks[i]._closed = true;
            delete trackById[this._tracks[i].trackId];
        }}
        this._tracks = [];
        this.readyState = 'detached';
        if (this._mediaElement && this._mediaElement._emssSource === this) {{
            this._mediaElement._emssSource = null;
        }}
        this._mediaElement = null;
        if (activeAttachedSource === this) activeAttachedSource = null;
    }};

    function detachMediaElementSource(el) {{
        var prev = el._emssSource;
        if (!prev) return;
        for (var i = 0; i < prev._tracks.length; i++) {{
            prev._tracks[i]._open = false;
            prev._tracks[i]._closed = true;
        }}
        prev.readyState = 'detached';
        prev._mediaElement = null;
        el._emssSource = null;
        if (activeAttachedSource === prev) activeAttachedSource = null;
        el._emssPaused = true;
    }}

    function attachMediaElementSource(el, srcObj) {{
        if (activeAttachedSource !== null && activeAttachedSource !== srcObj) {{
            recordEmssViolation(
                'source_bound_while_previous_attached',
                'new ElementaryMediaStreamSource bound to media element while previous source was never detached via SetSrc(nullptr)'
            );
        }}
        if (el._emssSource && el._emssSource !== srcObj) {{
            detachMediaElementSource(el);
        }}
        el._emssSource = srcObj;
        el._emssPaused = true;
        srcObj._mediaElement = el;
        srcObj.readyState = 'closed';
        activeAttachedSource = srcObj;
    }}

    if (typeof window.HTMLMediaElement !== 'undefined' && window.HTMLMediaElement.prototype) {{
        var mediaProto = window.HTMLMediaElement.prototype;
        var srcDesc = Object.getOwnPropertyDescriptor(mediaProto, 'src');
        if (srcDesc && typeof srcDesc.set === 'function' && typeof srcDesc.get === 'function') {{
            Object.defineProperty(mediaProto, 'src', {{
                configurable: true,
                enumerable: srcDesc.enumerable,
                get: function () {{ return srcDesc.get.call(this); }},
                set: function (val) {{
                    if (val === null || val === undefined || val === '') {{
                        detachMediaElementSource(this);
                    }} else if (typeof val === 'string' && urlToSource[val]) {{
                        attachMediaElementSource(this, urlToSource[val]);
                    }} else if (this._emssSource) {{
                        recordEmssViolation(
                            'source_bound_while_previous_attached',
                            'media element src overwritten while EMSS source was still attached'
                        );
                        detachMediaElementSource(this);
                    }}
                    return srcDesc.set.call(this, val);
                }}
            }});
        }}
        if (typeof mediaProto.play === 'function') {{
            var nativePlay = mediaProto.play;
            mediaProto.play = function () {{
                this._emssPaused = false;
                return nativePlay.apply(this, arguments);
            }};
        }}
        if (typeof mediaProto.pause === 'function') {{
            var nativePause = mediaProto.pause;
            mediaProto.pause = function () {{
                this._emssPaused = true;
                return nativePause.apply(this, arguments);
            }};
        }}
    }}

    if (typeof window.URL !== 'undefined' && typeof window.URL.createObjectURL === 'function') {{
        var nativeCreateObjectURL = window.URL.createObjectURL.bind(window.URL);
        window.URL.createObjectURL = function (obj) {{
            if (obj instanceof MockElementaryMediaStreamSource) {{
                var url = nativeCreateObjectURL(new Blob([], {{ type: 'application/octet-stream' }}));
                urlToSource[url] = obj;
                return url;
            }}
            return nativeCreateObjectURL(obj);
        }};
        if (typeof window.URL.revokeObjectURL === 'function') {{
            var nativeRevokeObjectURL = window.URL.revokeObjectURL.bind(window.URL);
            window.URL.revokeObjectURL = function (url) {{
                if (typeof url === 'string' && urlToSource[url]) delete urlToSource[url];
                return nativeRevokeObjectURL(url);
            }};
        }}
    }}

    window.tizentvwasm = {{
        availableApis: [{{
            name: 'ElementaryMediaStreamSource',
            version: '1.0',
            apiLevels: [1, 2, 3],
            features: ['base-emss', 'construct-with-modes', 'video-texture']
        }}],
        isApiFeatureSupported: function (api, feature) {{
            return api === 'ElementaryMediaStreamSource' &&
                (feature === 'base-emss' || feature === 'construct-with-modes' || feature === 'video-texture');
        }},
        ElementaryMediaStreamSource: MockElementaryMediaStreamSource,
        ElementaryMediaTrack: MockElementaryMediaTrack,
        SideThreadElementaryMediaTrack: {{
            appendPacketSync: function (trackHandle) {{
                var track = trackById[trackHandle];
                if (!track) {{
                    recordEmssViolation('append_unknown_track', 'appendPacketSync on unknown track handle ' + trackHandle);
                    throw makeEmssError('AppendInvalidTrackStateError', 'Append failed: invalid track state');
                }}
                return track._appendPacketImpl('appendPacketSync');
            }},
            appendPacketAsync: function (trackHandle) {{
                var track = trackById[trackHandle];
                if (!track) {{
                    recordEmssViolation('append_unknown_track', 'appendPacketAsync on unknown track handle ' + trackHandle);
                    throw makeEmssError('AppendInvalidTrackStateError', 'Append failed: invalid track state');
                }}
                return track._appendPacketImpl('appendPacketAsync');
            }}
        }},
        // Model the main-thread tizentvwasm surface observed on Samsung TVs. Native socket
        // detection must ignore these main-thread objects and probe the calling pthread Worker.
        SocketsHostBindings: {{
            create: function () {{ return -1; }},
            close: function () {{}},
            connect: function () {{ return -1; }},
            bind: function () {{ return -1; }},
            listen: function () {{ return -1; }},
            accept: function () {{ return -1; }},
            poll: function () {{ return 0; }},
            select: function () {{ return null; }},
            recv: function () {{ return -1; }},
            recvFrom: function () {{ return -1; }},
            recvMsg: function () {{ return -1; }},
            send: function () {{ return -1; }},
            sendTo: function () {{ return -1; }},
            sendMsg: function () {{ return -1; }},
            getSockOpt: function () {{ return null; }},
            setSockOpt: function () {{ return -1; }},
            getPeerName: function () {{ return null; }},
            getSockName: function () {{ return null; }},
            shutdown: function () {{ return -1; }}
        }},
        HostResolverSync: function () {{
            this.getHostByName = function () {{ throw new Error('HostResolverSync unavailable in E2E shim'); }};
        }}
    }};
}})();
"""


def _paeth(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def analyze_png(png_bytes):
    """Decode an 8-bit PNG in stdlib Python and compute pixel luma/color statistics."""
    if len(png_bytes) < 8 or png_bytes[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a valid PNG")
    pos = 8
    width = height = bit_depth = color_type = interlace = None
    palette = []
    idat = bytearray()
    while pos + 8 <= len(png_bytes):
        length = struct.unpack(">I", png_bytes[pos : pos + 4])[0]
        ctype = png_bytes[pos + 4 : pos + 8]
        start = pos + 8
        end = start + length
        if end + 4 > len(png_bytes):
            raise ValueError("truncated PNG chunk")
        chunk = png_bytes[start:end]
        pos = end + 4
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(">IIBBBBB", chunk)
        elif ctype == b"PLTE":
            palette = [(chunk[i], chunk[i + 1], chunk[i + 2]) for i in range(0, len(chunk) - 2, 3)]
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    if width is None or height is None or width == 0 or height == 0:
        raise ValueError("PNG missing valid IHDR")
    if bit_depth != 8:
        raise ValueError(f"unsupported PNG bit depth: {bit_depth}")
    if interlace != 0:
        raise ValueError("interlaced PNG is not supported")
    bpp_map = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
    if color_type not in bpp_map:
        raise ValueError(f"unsupported PNG color type: {color_type}")
    bpp = bpp_map[color_type]
    stride = width * bpp
    raw = zlib.decompress(bytes(idat))
    expected = height * (1 + stride)
    if len(raw) < expected:
        raise ValueError("PNG image data is shorter than expected")

    prev = bytearray(stride)
    # Stride down large 1080p images slightly so pure-Python analysis stays fast.
    step_y = max(1, height // 270)
    step_x = max(1, width // 480)
    sampled = 0
    non_black = 0
    distinct = set()
    luma_min = 255
    luma_max = 0
    luma_sum = 0.0
    luma_sq = 0.0

    offset = 0
    for y in range(height):
        filt = raw[offset]
        offset += 1
        row = bytearray(raw[offset : offset + stride])
        offset += stride
        if filt == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif filt == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif filt == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif filt == 4:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(left, up, up_left)) & 0xFF
        elif filt != 0:
            raise ValueError(f"unsupported PNG filter type: {filt}")
        prev = row
        if y % step_y != 0:
            continue
        for x in range(0, width, step_x):
            idx = x * bpp
            if color_type == 6:
                r, g, b = row[idx], row[idx + 1], row[idx + 2]
            elif color_type == 2:
                r, g, b = row[idx], row[idx + 1], row[idx + 2]
            elif color_type == 0 or color_type == 4:
                r = g = b = row[idx]
            else:
                pidx = row[idx]
                r, g, b = palette[pidx] if pidx < len(palette) else (0, 0, 0)
            sampled += 1
            if r > 16 or g > 16 or b > 16:
                non_black += 1
            if len(distinct) < 64:
                distinct.add((r >> 2, g >> 2, b >> 2))
            luma = (299 * r + 587 * g + 114 * b) // 1000
            if luma < luma_min:
                luma_min = luma
            if luma > luma_max:
                luma_max = luma
            luma_sum += luma
            luma_sq += luma * luma

    mean = luma_sum / sampled if sampled else 0.0
    var = max(0.0, (luma_sq / sampled) - mean * mean) if sampled else 0.0
    luma_std = math.sqrt(var)
    non_blank = (luma_max > luma_min) and (len(distinct) >= 2) and (luma_std >= 1.0)
    return {
        "width": width,
        "height": height,
        "sampled_pixels": sampled,
        "non_black_pixels": non_black,
        "distinct_colors": len(distinct),
        "luma_min": luma_min,
        "luma_max": luma_max,
        "luma_std": round(luma_std, 3),
        "non_blank": non_blank,
    }


class CdpClient:
    """Minimal stdlib RFC 6455 WebSocket client for Chrome DevTools Protocol."""

    def __init__(self, ws_url, timeout=30.0):
        parsed = urllib.parse.urlparse(ws_url)
        if parsed.scheme != "ws":
            raise ValueError(f"unsupported CDP scheme: {ws_url}")
        self.host = parsed.hostname or "127.0.0.1"
        self.port = parsed.port or 80
        self.path = parsed.path or "/"
        if parsed.query:
            self.path += "?" + parsed.query
        self.timeout = timeout
        self.sock = None
        self._buf = bytearray()
        self._frag_opcode = None
        self._fragments = bytearray()
        self._next_id = 1
        self.events = []
        self._event_handler = None

    def set_event_handler(self, handler):
        self._event_handler = handler

    def connect(self):
        self.sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        self.sock.settimeout(self.timeout)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {self.path} HTTP/1.1\r\n"
            f"Host: {self.host}:{self.port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "\r\n"
        )
        self.sock.sendall(req.encode("ascii"))
        while b"\r\n\r\n" not in self._buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("CDP handshake failed: connection closed")
            self._buf.extend(chunk)
        header_end = self._buf.index(b"\r\n\r\n") + 4
        header_text = bytes(self._buf[:header_end]).decode("latin-1")
        del self._buf[:header_end]
        lines = header_text.split("\r\n")
        if not lines or " 101 " not in lines[0]:
            raise ConnectionError(f"CDP handshake rejected: {lines[0] if lines else ''}")
        expected = base64.b64encode(
            hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()
        ).decode("ascii")
        headers = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        if headers.get("sec-websocket-accept") != expected:
            raise ConnectionError("CDP handshake failed: invalid Sec-WebSocket-Accept")
        return self

    def close(self):
        if self.sock is not None:
            try:
                self._send_frame(0x8, b"")
            except OSError:
                pass
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    def _send_frame(self, opcode, payload):
        mask = os.urandom(4)
        length = len(payload)
        header = bytearray([0x80 | (opcode & 0x0F)])
        if length < 126:
            header.append(0x80 | length)
        elif length < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", length))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", length))
        header.extend(mask)
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self.sock.sendall(bytes(header) + masked)

    def _try_parse_frame(self):
        # Peek header and payload non-destructively so mid-frame timeouts never desync _buf.
        if len(self._buf) < 2:
            return None
        b0, b1 = self._buf[0], self._buf[1]
        fin = (b0 & 0x80) != 0
        opcode = b0 & 0x0F
        masked = (b1 & 0x80) != 0
        length = b1 & 0x7F
        offset = 2
        if length == 126:
            if len(self._buf) < offset + 2:
                return None
            length = struct.unpack_from("!H", self._buf, offset)[0]
            offset += 2
        elif length == 127:
            if len(self._buf) < offset + 8:
                return None
            length = struct.unpack_from("!Q", self._buf, offset)[0]
            offset += 8
        if masked:
            if len(self._buf) < offset + 4:
                return None
            mask = bytes(self._buf[offset : offset + 4])
            offset += 4
        else:
            mask = None
        end = offset + length
        if len(self._buf) < end:
            return None
        payload = bytes(self._buf[offset:end])
        del self._buf[:end]
        if mask is not None:
            payload = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        return fin, opcode, payload

    def _read_frame(self, deadline):
        while True:
            parsed = self._try_parse_frame()
            if parsed is not None:
                return parsed
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise socket.timeout("timed out reading WebSocket frame")
            self.sock.settimeout(remaining)
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("WebSocket connection closed unexpectedly")
            self._buf.extend(chunk)

    def _read_message(self, timeout):
        deadline = time.monotonic() + timeout
        while True:
            fin, opcode, payload = self._read_frame(deadline)
            if opcode == 0x9:  # ping
                self._send_frame(0xA, payload)
                continue
            if opcode == 0xA:  # pong
                continue
            if opcode == 0x8:  # close
                raise ConnectionError("CDP WebSocket closed by browser")
            if opcode == 0x0:
                self._fragments.extend(payload)
                if fin:
                    out_opcode = self._frag_opcode
                    out_payload = bytes(self._fragments)
                    self._frag_opcode = None
                    self._fragments = bytearray()
                    return out_opcode, out_payload
            else:
                if fin:
                    return opcode, payload
                self._frag_opcode = opcode
                self._fragments = bytearray(payload)

    def _record_event(self, msg):
        self.events.append(msg)
        if self._event_handler is not None:
            self._event_handler(msg)

    def send(self, method, params=None, timeout=None):
        rid = self._next_id
        self._next_id += 1
        frame = {"id": rid, "method": method}
        if params is not None:
            frame["params"] = params
        self._send_frame(0x1, json.dumps(frame, separators=(",", ":")).encode("utf-8"))
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"CDP call timed out: {method}")
            opcode, payload = self._read_message(remaining)
            if opcode != 0x1:
                continue
            msg = json.loads(payload.decode("utf-8"))
            if "id" in msg and msg["id"] == rid:
                if "error" in msg:
                    raise RuntimeError(f"CDP error in {method}: {msg['error']}")
                return msg.get("result", {})
            if "method" in msg:
                self._record_event(msg)

    def pump_events(self, duration=0.25):
        deadline = time.monotonic() + duration
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            try:
                opcode, payload = self._read_message(remaining)
            except socket.timeout:
                break
            if opcode == 0x1:
                msg = json.loads(payload.decode("utf-8"))
                if "method" in msg:
                    self._record_event(msg)

    def evaluate(self, expression, await_promise=False, return_by_value=True, timeout=None):
        res = self.send(
            "Runtime.evaluate",
            {
                "expression": expression,
                "awaitPromise": bool(await_promise),
                "returnByValue": bool(return_by_value),
            },
            timeout=timeout,
        )
        exception = res.get("exceptionDetails")
        value = res.get("result", {}).get("value")
        return value, exception

    def capture_screenshot(self, timeout=20.0):
        res = self.send("Page.captureScreenshot", {"format": "png"}, timeout=timeout)
        return base64.b64decode(res["data"])


def find_chromium(explicit=None):
    if explicit:
        path = shutil.which(explicit) or explicit
        if not Path(path).is_file():
            raise RuntimeError(f"Chromium binary not found: {explicit}")
        return str(path)
    for name in ("chromium", "chromium-browser", "google-chrome"):
        found = shutil.which(name)
        if found:
            return found
    raise RuntimeError("Chromium binary not found (install chromium or pass --chromium)")


def wait_for_cdp_ws_url(profile_dir, proc, timeout=20.0):
    port_file = Path(profile_dir) / "DevToolsActivePort"
    deadline = time.monotonic() + timeout
    port = None
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"Chromium exited early with code {proc.returncode}")
        if port_file.is_file():
            lines = port_file.read_text(encoding="utf-8", errors="replace").splitlines()
            if lines and lines[0].strip().isdigit():
                port = int(lines[0].strip())
                break
        time.sleep(0.05)
    if port is None:
        raise TimeoutError("Chromium did not publish DevToolsActivePort")
    list_url = f"http://127.0.0.1:{port}/json/list"
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"Chromium exited early with code {proc.returncode}")
        try:
            req_timeout = min(2.0, max(0.1, deadline - time.monotonic()))
            with urllib.request.urlopen(list_url, timeout=req_timeout) as resp:
                targets = json.loads(resp.read().decode("utf-8"))
            for target in targets:
                if target.get("type") == "page" and target.get("webSocketDebuggerUrl"):
                    return target["webSocketDebuggerUrl"]
        except (urllib.error.URLError, OSError, ValueError):
            pass
        time.sleep(0.1)
    raise TimeoutError(f"CDP page target not ready on port {port}")


def _extract_console_text(event):
    method = event.get("method")
    params = event.get("params", {})
    if method == "Runtime.consoleAPICalled":
        level = params.get("type", "log")
        parts = []
        for arg in params.get("args", []):
            if "value" in arg:
                parts.append(str(arg["value"]))
            elif "description" in arg:
                parts.append(str(arg["description"]))
            else:
                parts.append(arg.get("type", ""))
        return level, " ".join(parts)
    if method == "Log.entryAdded":
        entry = params.get("entry", {})
        return entry.get("level", "info"), entry.get("text", "")
    if method == "Runtime.exceptionThrown":
        details = params.get("exceptionDetails", {})
        exc = details.get("exception", {})
        text = exc.get("description") or details.get("text") or "uncaught exception"
        return "exception", text
    return None, None


def _is_wasm_abort(text):
    return any(marker in text for marker in WASM_ABORT_MARKERS)


def _is_tizentvwasm_error(text):
    return "tizentvwasm" in text and ("ReferenceError" in text or "not defined" in text or "TypeError" in text)


def _is_worker_error(text):
    return (
        "ReferenceError" in text
        or "window is not defined" in text
        or "pthread sent an error" in text
        or "worker.onerror" in text
    )


class _FreezeRegressionMock:
    """Deterministic offline Xbox API mock for Tizen region-switch and game-launch regressions."""

    def __init__(self):
        self._lock = threading.Lock()
        self.cloud_login_calls = 0
        self.cloud_play_calls = 0
        self.cloud_play_event = threading.Event()
        self.urls = []

    def get_cloud_play_calls(self):
        with self._lock:
            return self.cloud_play_calls

    def seed_entries(self):
        future_exp = int(time.time()) + 86400
        tokens = {
            "msa": {"refresh_token": "mock-refresh-token"},
            "cloud": {
                "tokens": [
                    {
                        "offering": "xgpuweb",
                        "gsToken": "mock-cloud-gs",
                        "baseUri": "https://weu.core.gssv-play-prod.xboxlive.com",
                        "region": "WestEurope",
                        "expires": future_exp,
                    }
                ]
            },
            "xhome": {
                "gsToken": "mock-xhome-gs",
                "baseUri": "https://weu.core.gssv-play-prodxhome.xboxlive.com",
                "region": "WestEurope",
                "expires": future_exp,
            },
            "regions": ["WestEurope", "EastUS", "JapanEast"],
            "preferred_region": "",
            "region_bypass": "off",
        }
        startup = {
            "version": 1,
            "profile": {
                "gamertag": "MockPlayer",
                "display_name": "MockPlayer",
                "real_name": "",
                "picture_url": "",
            },
            "titles": [
                {
                    "id": "MOCKGAME0001",
                    "product_id": "9MOCKGAME0001",
                    "name": "Mock Cloud Game",
                    "artwork": "",
                    "owned": False,
                    "game_pass": True,
                    "free_to_play": False,
                    "early_access": False,
                    "cloud_playable": True,
                    "recent": True,
                    "recent_rank": 0,
                    "added_rank": 0,
                    "meta_loaded": True,
                    "programs": [],
                    "last_played_epoch": 1700000000,
                },
                {
                    "id": "MOCKGAME0002",
                    "product_id": "9MOCKGAME0002",
                    "name": "Mock Retro Classics",
                    "artwork": "",
                    "owned": False,
                    "game_pass": False,
                    "free_to_play": True,
                    "early_access": False,
                    "cloud_playable": True,
                    "recent": False,
                    "recent_rank": 1,
                    "added_rank": 1,
                    "meta_loaded": True,
                    "programs": [],
                    "last_played_epoch": 0,
                },
            ],
            "consoles": [],
        }
        return [
            {
                "path": "tokens.json",
                "b64": base64.b64encode(json.dumps(tokens).encode("utf-8")).decode("ascii"),
            },
            {
                "path": "cache/startup.json",
                "b64": base64.b64encode(json.dumps(startup).encode("utf-8")).decode("ascii"),
            },
        ]

    def handle(self, method, url, headers, body_bytes):
        with self._lock:
            self.urls.append(f"{method} {url}")

        def ok_json(obj):
            return 200, json.dumps(obj).encode("utf-8")

        if "login.microsoftonline.com/consumers/oauth2/v2.0/token" in url:
            return ok_json({"access_token": "mock-msa", "refresh_token": "mock-refresh-token", "expires_in": 3600})
        if "user.auth.xboxlive.com/user/authenticate" in url:
            return ok_json({"Token": "mock-user-token"})
        if "xsts.auth.xboxlive.com/xsts/authorize" in url:
            return ok_json({
                "Token": "mock-xsts-token",
                "DisplayClaims": {"xui": [{"uhs": "mock-uhs", "xid": "2535000000000001", "gtg": "MockPlayer"}]},
            })
        if "xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user" in url or \
                "xgpuwebf2p.gssv-play-prod.xboxlive.com/v2/login/user" in url:
            # Delay briefly so rapid region-switch clicks overlap with an in-flight Auth refresh.
            time.sleep(0.25)
            with self._lock:
                self.cloud_login_calls += 1
            return ok_json({
                "gsToken": "mock-cloud-gs-refreshed",
                "durationInSeconds": 14400,
                "offeringSettings": {
                    "regions": [
                        {"name": "WestEurope", "baseUri": "https://weu.core.gssv-play-prod.xboxlive.com", "isDefault": True},
                        {"name": "EastUS", "baseUri": "https://eus.core.gssv-play-prod.xboxlive.com", "isDefault": False},
                        {"name": "JapanEast", "baseUri": "https://jpe.core.gssv-play-prod.xboxlive.com", "isDefault": False},
                    ]
                },
            })
        if "xhome.gssv-play-prod.xboxlive.com/v2/login/user" in url:
            return ok_json({
                "gsToken": "mock-xhome-gs",
                "durationInSeconds": 14400,
                "offeringSettings": {
                    "regions": [
                        {"name": "WestEurope", "baseUri": "https://weu.core.gssv-play-prodxhome.xboxlive.com", "isDefault": True},
                    ]
                },
            })
        if "profile.xboxlive.com/" in url:
            return ok_json({
                "profileUsers": [{
                    "settings": [
                        {"id": "ModernGamertag", "value": "MockPlayer"},
                        {"id": "Gamertag", "value": "MockPlayer"},
                        {"id": "GameDisplayName", "value": "MockPlayer"},
                    ]
                }]
            })
        if "/v2/titles/mru" in url:
            return ok_json({"results": [{"titleId": "MOCKGAME0001"}]})
        if "/v2/titles" in url:
            return ok_json({
                "results": [
                    {
                        "titleId": "MOCKGAME0001",
                        "details": {
                            "productId": "9MOCKGAME0001",
                            "hasEntitlement": True,
                            "programs": ["GPULTIMATE"],
                        },
                    },
                    {
                        "titleId": "MOCKGAME0002",
                        "details": {
                            "productId": "9MOCKGAME0002",
                            "hasEntitlement": True,
                            "programs": ["F2P"],
                        },
                    },
                ]
            })
        if "/v6/servers/home" in url:
            return ok_json({"results": []})
        if "/v1/waittime/" in url:
            return ok_json({"estimatedProvisioningTimeInSeconds": 10})
        if "/v5/sessions/cloud/play" in url:
            with self._lock:
                self.cloud_play_calls += 1
            self.cloud_play_event.set()
            return ok_json({"sessionPath": "v5/sessions/cloud/mock-session-1"})
        if "/v5/sessions/cloud/mock-session-1/state" in url:
            # Stay provisioning so Back cancellation from Screen::Busy is exercised cleanly.
            time.sleep(0.2)
            return ok_json({"state": "WaitingForResources"})
        if "/v5/sessions/cloud/mock-session-1" in url and method.upper() == "DELETE":
            return 204, b""
        return 404, b"{}"


def _focus_settings_row(cdp, target_category_id, target_setting_id, deadline, remaining_timeout):
    """Navigate Settings categories and rows to focus target_setting_id via Tizen remote keys."""
    cat_order = ["category:audio_video", "category:streaming", "category:input", "category:account"]
    for _ in range(30):
        st = _get_diag_state(cdp, timeout=remaining_timeout())
        if st.get("screen") != "settings":
            return st
        focus = st.get("focus") or {}
        fid = focus.get("id", "")
        if fid == target_setting_id:
            return st
        if focus.get("kind") == "category":
            if fid == target_category_id:
                _press_key(cdp, 39, timeout=remaining_timeout(), settle=0.3)
            elif fid in cat_order and target_category_id in cat_order:
                key = 40 if cat_order.index(target_category_id) > cat_order.index(fid) else 38
                _press_key(cdp, key, timeout=remaining_timeout(), settle=0.3)
            else:
                _press_key(cdp, 40, timeout=remaining_timeout(), settle=0.3)
        else:
            actions = st.get("actions") or []
            row_ids = [a.get("id") for a in actions if a.get("kind") in ("setting", "action")]
            if target_setting_id in row_ids:
                cur_i = row_ids.index(fid) if fid in row_ids else 0
                tgt_i = row_ids.index(target_setting_id)
                key = 40 if tgt_i > cur_i else 38
                _press_key(cdp, key, timeout=remaining_timeout(), settle=0.25)
            else:
                _press_key(cdp, 37, timeout=remaining_timeout(), settle=0.3)
        if time.monotonic() >= deadline:
            break
    return _get_diag_state(cdp, timeout=remaining_timeout())


def run_freeze_regression_checks(chromium, extract_dir, tizen_version, timeout):
    """Verify rapid Cloud Region switching and cloud game launch do not freeze or throw worker errors."""
    started = time.monotonic()
    deadline = started + timeout
    profile_dir = tempfile.mkdtemp(prefix=f"xc-tizen-reg-{tizen_version}-")
    mock = _FreezeRegressionMock()
    checks = []
    errors = []
    console_lines = []
    exceptions = []
    wasm_aborts = []
    worker_errors = []
    proc = None
    cdp = None

    def record_check(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            errors.append(f"{name}: {detail}" if detail else name)

    def remaining_timeout(cap=None):
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError(f"freeze regression timed out after {timeout}s")
        return min(rem, cap) if cap is not None else rem

    def on_event(event):
        level, text = _extract_console_text(event)
        if level is None:
            return
        console_lines.append(f"[{tizen_version}/regression] {level}: {text}")
        if _is_worker_error(text):
            worker_errors.append(text[:240])
        if level == "exception":
            exceptions.append(text[:240])
            if _is_wasm_abort(text):
                wasm_aborts.append(text[:240])
            return
        if _is_wasm_abort(text):
            wasm_aborts.append(text[:240])

    try:
        with WidgetServer(extract_dir, live_auth=False, mock_handler=mock.handle) as server:
            target_url = f"{server.base_url}/index.html?xc_debug=1"
            cmd = [
                chromium,
                "--headless=new",
                "--no-sandbox",
                "--disable-gpu-sandbox",
                "--disable-dev-shm-usage",
                "--enable-unsafe-swiftshader",
                "--use-gl=angle",
                "--use-angle=swiftshader",
                "--ignore-gpu-blocklist",
                "--window-size=1920,1080",
                "--autoplay-policy=no-user-gesture-required",
                "--no-first-run",
                "--no-default-browser-check",
                "--disable-background-networking",
                "--disable-sync",
                "--disable-extensions",
                "--disable-component-update",
                "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1, EXCLUDE localhost",
                f"--user-data-dir={profile_dir}",
                "--remote-debugging-port=0",
                "about:blank",
            ]
            stderr_file = tempfile.TemporaryFile()
            proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=stderr_file)
            ws_url = wait_for_cdp_ws_url(profile_dir, proc, timeout=remaining_timeout(25.0))
            cdp = CdpClient(ws_url, timeout=remaining_timeout(30.0)).connect()
            cdp.set_event_handler(on_event)
            cdp.send("Page.enable", timeout=remaining_timeout())
            cdp.send("Runtime.enable", timeout=remaining_timeout())
            cdp.send("Log.enable", timeout=remaining_timeout())
            cdp.send(
                "Emulation.setDeviceMetricsOverride",
                {"width": 1920, "height": 1080, "deviceScaleFactor": 1, "mobile": False},
                timeout=remaining_timeout(),
            )
            cdp.send("Page.addScriptToEvaluateOnNewDocument", {"source": build_tizen_shim_js(tizen_version)},
                     timeout=remaining_timeout())
            cdp.send(
                "Page.addScriptToEvaluateOnNewDocument",
                {
                    "source": build_debug_bootstrap_js(
                        seed_entries=mock.seed_entries(),
                        proxy_url=server.mock_proxy_url,
                    )
                },
                timeout=remaining_timeout(),
            )
            cdp.send("Page.navigate", {"url": target_url}, timeout=remaining_timeout())

            # Wait for seeded Home with titles visible.
            home_ready = False
            home_state = {}
            home_wait_end = min(deadline, time.monotonic() + 25.0)
            while time.monotonic() < home_wait_end:
                cdp.pump_events(remaining_timeout(0.3))
                if wasm_aborts:
                    break
                val, exc = cdp.evaluate(
                    "Boolean(window.__xcDiag && typeof window.__xcDiag.state === 'function')",
                    timeout=remaining_timeout(5.0),
                )
                if exc is None and val is True:
                    cur = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                    if cur.get("screen") == "home" and _count_actions_by_kind(cur, "title") > 0:
                        home_state = cur
                        home_ready = True
                        break
            record_check(
                "regression_home_ready",
                home_ready,
                f"screen={home_state.get('screen')} titles={_count_actions_by_kind(home_state, 'title')}",
            )

            if home_ready:
                # (a) Open Settings -> Streaming -> Cloud region and cycle twice rapidly while
                # maybe_refresh() hits the mock auth login endpoint (250 ms latency).
                set_state = _open_screen_via_guide(cdp, "guide:settings", "settings", deadline, remaining_timeout)
                reg_state = _focus_settings_row(
                    cdp, "category:streaming", "setting:cloud_region", deadline, remaining_timeout
                )
                focused_region = (reg_state.get("focus") or {}).get("id") == "setting:cloud_region"
                if focused_region:
                    # Enter edit mode, cycle Right once, wait 150 ms so maybe_refresh() starts
                    # ensure_session() in flight, then immediately cycle Right a second time.
                    _press_key(cdp, 13, timeout=remaining_timeout(5.0), settle=0.15)
                    _press_key(cdp, 39, timeout=remaining_timeout(5.0), settle=0.15)
                    _press_key(cdp, 39, timeout=remaining_timeout(5.0), settle=0.25)
                    # Exit edit mode and navigate Down to verify Settings remains responsive.
                    _press_key(cdp, 13, timeout=remaining_timeout(5.0), settle=0.2)
                    _press_key(cdp, 40, timeout=remaining_timeout(5.0), settle=0.25)
                    after_region = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                    region_ok = (
                        after_region.get("screen") == "settings"
                        and (after_region.get("focus") or {}).get("id") != "setting:cloud_region"
                    )
                else:
                    after_region = reg_state
                    region_ok = False
                record_check(
                    "region_switch_no_freeze",
                    focused_region and region_ok,
                    f"focused_region={focused_region} after_focus={(after_region.get('focus') or {}).get('id')} "
                    f"screen={after_region.get('screen')}",
                )

                # Close Settings back to Home.
                for _ in range(4):
                    st = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                    if st.get("screen") == "home" and not _has_modal(st):
                        break
                    _press_key(cdp, 10009, timeout=remaining_timeout(5.0), settle=0.4)

                # (b) Inject a virtual gamepad so controller preflight is bypassed, launch a cloud
                # title, verify /v5/sessions/cloud/play is reached with zero worker/ReferenceError
                # console errors, and verify Back cleanly cancels back to Home. The whole
                # launch-and-cancel cycle runs twice: the second session must reach the session API
                # again after the first one was torn down (Refs #90).
                cdp.evaluate(
                    "window.__xcDiag.gamepad(0, true, 0, 0, 0, 0, 0, 0, 0, false);",
                    timeout=remaining_timeout(5.0),
                )
                cdp.pump_events(remaining_timeout(0.2))

                for session in (1, 2):
                    mock.cloud_play_event.clear()
                    cur = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                    # Focus a title on Home if header is focused, then press Enter -> GameDetail -> Enter.
                    if (cur.get("focus") or {}).get("kind") == "nav":
                        _press_key(cdp, 40, timeout=remaining_timeout(5.0), settle=0.3)
                    _press_key(cdp, 13, timeout=remaining_timeout(5.0), settle=0.5)
                    det = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                    if det.get("screen") == "game_detail":
                        _press_key(cdp, 13, timeout=remaining_timeout(5.0), settle=0.4)

                    play_deadline = min(deadline, time.monotonic() + 12.0)
                    saw_busy = False
                    while time.monotonic() < play_deadline:
                        cdp.pump_events(remaining_timeout(0.25))
                        st = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                        if st.get("screen") == "busy":
                            saw_busy = True
                        if mock.cloud_play_event.is_set():
                            break
                    reached_play = mock.cloud_play_event.is_set()
                    play_calls = mock.get_cloud_play_calls()
                    suffix = "" if session == 1 else "_second_session"
                    record_check(
                        f"cloud_launch_reaches_session_api{suffix}",
                        reached_play,
                        f"session={session} cloud_play_calls={play_calls} saw_busy={saw_busy}",
                    )

                    # Cancel out of Screen::Busy via Back (Return=10009) and confirm clean return to Home.
                    _press_key(cdp, 10009, timeout=remaining_timeout(5.0), settle=0.4)
                    cancel_deadline = min(deadline, time.monotonic() + 10.0)
                    returned_home = False
                    final_state = {}
                    while time.monotonic() < cancel_deadline:
                        cdp.pump_events(remaining_timeout(0.25))
                        final_state = _get_diag_state(cdp, timeout=remaining_timeout(5.0))
                        if final_state.get("screen") == "home" and not final_state.get("busy"):
                            returned_home = True
                            break
                    record_check(
                        f"cloud_launch_cancel_returns_home{suffix}",
                        returned_home,
                        f"session={session} screen={final_state.get('screen')} busy={final_state.get('busy')}",
                    )
                    if not (reached_play and returned_home):
                        break

                total_play_calls = mock.get_cloud_play_calls()
                record_check(
                    "cloud_second_session_play_count",
                    total_play_calls >= 2,
                    f"cloud_play_calls={total_play_calls}",
                )

            _check_emss_violations(cdp, "regression_emss_zero_violations", record_check, remaining_timeout(5.0))

            rem = deadline - time.monotonic()
            if rem > 0:
                cdp.pump_events(min(0.3, rem))
            record_check("regression_zero_worker_errors", not worker_errors,
                         f"count={len(worker_errors)}" + (f" first={worker_errors[0]}" if worker_errors else ""))
            record_check("regression_zero_js_exceptions", not exceptions, f"count={len(exceptions)}")
            record_check("regression_zero_wasm_aborts", not wasm_aborts, f"count={len(wasm_aborts)}")
    except Exception as exc:
        errors.append(f"regression_runner_error: {exc}")
        console_lines.append(f"[{tizen_version}/regression] runner_error: {exc}")
    finally:
        if cdp is not None:
            cdp.close()
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3.0)
        shutil.rmtree(profile_dir, ignore_errors=True)

    return {
        "checks": checks,
        "errors": errors,
        "exceptions": exceptions,
        "wasm_aborts": wasm_aborts,
        "worker_errors": worker_errors,
        "console_lines": console_lines,
    }


def _check_emss_violations(cdp, check_name, record_check, timeout):
    """Fail closed unless __xcTizenShim.emssViolations is present, a list, and empty."""
    emss_violations, emss_exc = cdp.evaluate(
        "(window.__xcTizenShim && Array.isArray(window.__xcTizenShim.emssViolations))"
        " ? window.__xcTizenShim.emssViolations.slice() : null",
        timeout=timeout,
    )
    if emss_exc is not None:
        record_check(check_name, False, f"eval_error={emss_exc}")
    elif not isinstance(emss_violations, list):
        record_check(check_name, False, "shim_missing_or_invalid")
    else:
        record_check(
            check_name,
            not emss_violations,
            f"count={len(emss_violations)}" + (f" first={emss_violations[0]}" if emss_violations else ""),
        )


def _has_modal(state):
    modal = state.get("modal") if isinstance(state, dict) else None
    return bool(modal) and modal != "none"


def _press_key(cdp, key_code, timeout=10.0, settle=0.4):
    cdp.evaluate(
        f"window.__xcDiag.key({int(key_code)}, true); window.__xcDiag.key({int(key_code)}, false);",
        timeout=timeout,
    )
    cdp.pump_events(settle)


def _get_diag_state(cdp, timeout=10.0):
    val, exc = cdp.evaluate("window.__xcDiag.state()", timeout=timeout)
    if exc is None and isinstance(val, dict):
        return val
    return {}


def _navigate_header_and_open(cdp, target_nav_id, target_screen, deadline, remaining_timeout):
    """Focus the top header bar and select target_nav_id using Tizen remote keys."""
    order = ["nav:guide", "nav:home", "nav:library", "nav:search", "nav:consoles", "nav:controllers", "nav:profile"]
    for _ in range(20):
        st = _get_diag_state(cdp, timeout=remaining_timeout())
        if st.get("screen") == target_screen and not _has_modal(st):
            return st
        focus = st.get("focus") or {}
        fid = focus.get("id", "")
        if _has_modal(st):
            _press_key(cdp, 10009, timeout=remaining_timeout(), settle=0.45)
        elif fid == target_nav_id:
            _press_key(cdp, 13, timeout=remaining_timeout(), settle=0.7)
            st2 = _get_diag_state(cdp, timeout=remaining_timeout())
            if st2.get("screen") == target_screen:
                return st2
        elif fid in order and target_nav_id in order:
            cur_i = order.index(fid)
            tgt_i = order.index(target_nav_id)
            key = 39 if tgt_i > cur_i else 37
            _press_key(cdp, key, timeout=remaining_timeout(), settle=0.35)
        else:
            _press_key(cdp, 38, timeout=remaining_timeout(), settle=0.45)
        if time.monotonic() >= deadline:
            break
    return _get_diag_state(cdp, timeout=remaining_timeout())


def _open_screen_via_guide(cdp, target_focus_id, target_screen, deadline, remaining_timeout):
    """Open Guide overlay with Info key (457) and activate target_focus_id using 2D remote keys."""
    dock_order = ["guide:controllers", "guide:settings", "guide:sign_out", "guide:quit"]
    list_order = [
        "guide:profile",
        "guide:play",
        "guide:home",
        "guide:library",
        "guide:consoles",
        "guide:recent",
        "guide:search",
    ]
    for _ in range(24):
        st = _get_diag_state(cdp, timeout=remaining_timeout())
        if st.get("screen") == target_screen and not _has_modal(st):
            return st
        if st.get("modal") != "guide":
            _press_key(cdp, 457, timeout=remaining_timeout(), settle=0.55)
            continue
        focus_id = (st.get("focus") or {}).get("id", "")
        if focus_id == target_focus_id:
            _press_key(cdp, 13, timeout=remaining_timeout(), settle=0.75)
        elif focus_id in dock_order:
            if target_focus_id in dock_order:
                key = 39 if dock_order.index(target_focus_id) > dock_order.index(focus_id) else 37
                _press_key(cdp, key, timeout=remaining_timeout(), settle=0.35)
            else:
                _press_key(cdp, 38, timeout=remaining_timeout(), settle=0.35)
        elif focus_id in list_order and target_focus_id in list_order:
            key = 40 if list_order.index(target_focus_id) > list_order.index(focus_id) else 38
            _press_key(cdp, key, timeout=remaining_timeout(), settle=0.35)
        else:
            _press_key(cdp, 40, timeout=remaining_timeout(), settle=0.35)
        if time.monotonic() >= deadline:
            break
    return _get_diag_state(cdp, timeout=remaining_timeout())


def _count_actions_by_kind(state, kind):
    actions = state.get("actions") if isinstance(state, dict) else None
    if not isinstance(actions, list):
        return 0
    return sum(1 for a in actions if isinstance(a, dict) and a.get("kind") == kind)


def _sanitize_state_for_summary(state):
    """Return a PII-free subset of diag state (no labels, names, gamertags, emails, or IPs)."""
    if not isinstance(state, dict):
        return None
    update = state.get("update") if isinstance(state.get("update"), dict) else {}
    return {
        "screen": state.get("screen"),
        "modal": state.get("modal"),
        "idle": state.get("idle"),
        "busy": state.get("busy"),
        "loading": state.get("loading"),
        "has_error": state.get("has_error"),
        "modern_tv": state.get("modern_tv"),
        "cloudgame_capable": state.get("cloudgame_capable"),
        "tizen_release": state.get("tizen_release"),
        "search_results": state.get("search_results"),
        "current_version": update.get("current_version"),
        "titles_visible": _count_actions_by_kind(state, "title"),
        "consoles_visible": _count_actions_by_kind(state, "console"),
    }


def run_single_case(chromium, base_url, tizen_version, mode, timeout, out_dir, save_screenshots,
                    seed_entries=None, proxy_url=None, tour=False):
    """Run one headless Chromium verification case (version x debug/release)."""
    started = time.monotonic()
    deadline = started + timeout
    sanitize_output = bool(tour or seed_entries or proxy_url)
    profile_dir = tempfile.mkdtemp(prefix=f"xc-tizen-prof-{tizen_version}-{mode}-")
    target_url = f"{base_url}/index.html?xc_debug=1" if mode == "debug" else f"{base_url}/index.html"
    checks = []
    console_lines = []
    exceptions = []
    wasm_aborts = []
    tizentvwasm_errors = []
    errors = []
    state = None
    pixel_stats = None
    canvas_pixel_stats = None
    screenshot_path = None
    canvas_screenshot_path = None
    tour_info = None
    proc = None
    cdp = None

    def record_check(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            errors.append(f"{name}: {detail}" if detail else name)

    def remaining_timeout(cap=None):
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError(f"case timed out after {timeout}s")
        return min(rem, cap) if cap is not None else rem

    def on_event(event):
        level, text = _extract_console_text(event)
        if level is None:
            return
        if not sanitize_output:
            console_lines.append(f"[{tizen_version}/{mode}] {level}: {text}")
        if _is_tizentvwasm_error(text):
            tizentvwasm_errors.append(text[:200])
        if _is_worker_error(text):
            exceptions.append(text if not sanitize_output else text[:200])
        if level == "exception":
            exceptions.append(text if not sanitize_output else text[:200])
            if _is_wasm_abort(text):
                wasm_aborts.append(text if not sanitize_output else text[:200])
            return
        if _is_wasm_abort(text):
            wasm_aborts.append(text if not sanitize_output else text[:200])

    try:
        cmd = [
            chromium,
            "--headless=new",
            "--no-sandbox",
            "--disable-gpu-sandbox",
            "--disable-dev-shm-usage",
            "--enable-unsafe-swiftshader",
            "--use-gl=angle",
            "--use-angle=swiftshader",
            "--ignore-gpu-blocklist",
            "--window-size=1920,1080",
            "--autoplay-policy=no-user-gesture-required",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-background-networking",
            "--disable-sync",
            "--disable-extensions",
            "--disable-component-update",
            "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1, EXCLUDE localhost",
            f"--user-data-dir={profile_dir}",
            "--remote-debugging-port=0",
            "about:blank",
        ]
        stderr_file = tempfile.TemporaryFile()
        proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=stderr_file)
        ws_url = wait_for_cdp_ws_url(profile_dir, proc, timeout=remaining_timeout(25.0))
        cdp = CdpClient(ws_url, timeout=remaining_timeout(30.0)).connect()
        cdp.set_event_handler(on_event)
        cdp.send("Page.enable", timeout=remaining_timeout())
        cdp.send("Runtime.enable", timeout=remaining_timeout())
        cdp.send("Log.enable", timeout=remaining_timeout())
        cdp.send(
            "Emulation.setDeviceMetricsOverride",
            {"width": 1920, "height": 1080, "deviceScaleFactor": 1, "mobile": False},
            timeout=remaining_timeout(),
        )
        cdp.send("Page.addScriptToEvaluateOnNewDocument", {"source": build_tizen_shim_js(tizen_version)},
                 timeout=remaining_timeout())
        # Strictly debug-only: release mode never receives __xcSeedFiles or __xcHttpProxy.
        if mode == "debug" and (seed_entries or proxy_url):
            cdp.send(
                "Page.addScriptToEvaluateOnNewDocument",
                {"source": build_debug_bootstrap_js(seed_entries=seed_entries, proxy_url=proxy_url)},
                timeout=remaining_timeout(),
            )
        cdp.send("Page.navigate", {"url": target_url}, timeout=remaining_timeout())

        called_run_ok = False
        called_run_ms = None
        called_run_reason = "timeout"
        called_run_started = time.monotonic()
        called_run_deadline = min(deadline, called_run_started + 10.0)
        while time.monotonic() < called_run_deadline:
            cdp.pump_events(remaining_timeout(0.1))
            if wasm_aborts:
                called_run_reason = "wasm_abort"
                break
            val, exc = cdp.evaluate(
                "Boolean((typeof calledRun !== 'undefined' && calledRun === true) || "
                "(window.Module && window.Module.calledRun === true))",
                timeout=remaining_timeout(5.0),
            )
            if exc is None and val is True:
                called_run_ok = True
                called_run_reason = "ready"
                called_run_ms = int((time.monotonic() - called_run_started) * 1000)
                break
        record_check(
            "startup_called_run_prompt",
            called_run_ok and called_run_ms is not None and called_run_ms <= 10000,
            f"called_run={called_run_ok} elapsed_ms={called_run_ms} reason={called_run_reason}",
        )

        if mode == "debug":
            ready = False
            while time.monotonic() < deadline:
                cdp.pump_events(remaining_timeout(0.25))
                if wasm_aborts:
                    break
                val, exc = cdp.evaluate(
                    "Boolean(window.__xcDebugRequested === true && window.__xcDiag && "
                    "typeof window.__xcDiag.state === 'function')",
                    timeout=remaining_timeout(),
                )
                if exc is None and val is True:
                    ready = True
                    break
            record_check("debug_hooks_ready", ready, "window.__xcDiag became available" if ready else "timed out")

            if ready:
                # Let a few frames render before reading state and capturing screenshots.
                deadline_state = min(deadline, time.monotonic() + 15.0)
                while time.monotonic() < deadline_state:
                    cdp.pump_events(remaining_timeout(0.3))
                    raw_state, exc = cdp.evaluate("window.__xcDiag.state()", timeout=remaining_timeout())
                    if exc is None and isinstance(raw_state, dict) and raw_state.get("screen"):
                        state = raw_state
                        break
                if state is not None:
                    has_fields = (
                        isinstance(state.get("screen"), str)
                        and isinstance(state.get("tizen_release"), str)
                        and isinstance(state.get("focus"), dict)
                        and isinstance(state.get("update"), dict)
                        and bool(state["update"].get("current_version"))
                    )
                    record_check("diag_state_fields", has_fields, json.dumps(state.get("screen")))
                    release = str(state.get("tizen_release", ""))
                    record_check(
                        "tizen_version_detected",
                        release == tizen_version or release.startswith(tizen_version + "."),
                        f"expected={tizen_version} actual={release}",
                    )
                    probe, probe_exc = cdp.evaluate(
                        "(function(){"
                        "return {"
                        "nativeSockets: (window.__xcDiag && typeof window.__xcDiag.nativeSockets === 'function')"
                        " ? window.__xcDiag.nativeSockets() : null,"
                        "hasSocketProbe: typeof window.xcTizenHasNativeSockets === 'function',"
                        "hasUaProbe: typeof window.xcTizenIsTvUserAgent === 'function'"
                        "};"
                        "})()",
                        timeout=remaining_timeout(),
                    )
                    probe = probe or {}
                    record_check(
                        "worker_native_socket_probe",
                        probe_exc is None and probe.get("nativeSockets") is False
                        and probe.get("hasSocketProbe") is True and probe.get("hasUaProbe") is True,
                        f"nativeSockets={probe.get('nativeSockets')!r} "
                        f"probes={probe.get('hasSocketProbe')}/{probe.get('hasUaProbe')}",
                    )
                else:
                    record_check("diag_state_fields", False, "window.__xcDiag.state() returned empty")

                # Verify optional-only key registration and active shim rejection of mandatory keys.
                shim_info, _ = cdp.evaluate(
                    "(function(){"
                    "var s = window.__xcTizenShim;"
                    "var mandatoryProbe = {};"
                    "try { window.tizen.tvinputdevice.registerKeyBatch(['Return']); mandatoryProbe.batch = 'allowed'; }"
                    "catch (e) { mandatoryProbe.batch = e && e.name || String(e); }"
                    "try { window.tizen.tvinputdevice.registerKey('Exit'); mandatoryProbe.single = 'allowed'; }"
                    "catch (e) { mandatoryProbe.single = e && e.name || String(e); }"
                    "return {"
                    "registered: s.registeredKeys.slice(),"
                    "batchCount: s.batchCalls.length,"
                    "appRejectedBeforeProbe: s.rejectedKeys.slice(0, Math.max(0, s.rejectedKeys.length - 2)),"
                    "mandatoryProbe: mandatoryProbe"
                    "};"
                    "})()",
                    timeout=remaining_timeout(),
                )
                registered = set((shim_info or {}).get("registered", []))
                mandatory_hit = sorted(registered & set(MANDATORY_TIZEN_KEYS))
                app_rejected = (shim_info or {}).get("appRejectedBeforeProbe", [])
                probe = (shim_info or {}).get("mandatoryProbe", {})
                record_check(
                    "optional_keys_only",
                    bool(registered) and not mandatory_hit and not app_rejected,
                    f"registered={len(registered)} mandatory_hit={mandatory_hit} rejected={app_rejected}",
                )
                record_check(
                    "shim_rejects_mandatory_keys",
                    probe.get("batch") == "InvalidValuesError" and probe.get("single") == "InvalidValuesError",
                    json.dumps(probe),
                )

                # Wait briefly for a painted frame after navigation/offline error handling.
                cdp.pump_events(remaining_timeout(1.5))
                png = cdp.capture_screenshot(timeout=remaining_timeout(20.0))
                pixel_stats = analyze_png(png)
                record_check(
                    "webgl_screenshot_non_blank",
                    pixel_stats["non_blank"],
                    f"distinct={pixel_stats['distinct_colors']} std={pixel_stats['luma_std']}",
                )
                if save_screenshots:
                    screenshot_path = str(Path(out_dir) / f"tizen-{tizen_version}-debug.png")
                    Path(screenshot_path).write_bytes(png)

                canvas_url, _ = cdp.evaluate(
                    "window.__xcDiag.screenshot()",
                    await_promise=True,
                    timeout=remaining_timeout(10.0),
                )
                if isinstance(canvas_url, str) and canvas_url.startswith("data:image/png;base64,"):
                    canvas_png = base64.b64decode(canvas_url.split(",", 1)[1])
                    canvas_pixel_stats = analyze_png(canvas_png)
                    if save_screenshots:
                        canvas_screenshot_path = str(Path(out_dir) / f"tizen-{tizen_version}-debug-canvas.png")
                        Path(canvas_screenshot_path).write_bytes(canvas_png)

                # Inject Tizen remote keys and synthetic gamepad state; confirm app stays responsive.
                alive_after_input, exc = cdp.evaluate(
                    "(function(){"
                    "window.__xcDiag.key(40, true); window.__xcDiag.key(40, false);"
                    "window.__xcDiag.key(39, true); window.__xcDiag.key(39, false);"
                    "window.__xcDiag.key(38, true); window.__xcDiag.key(38, false);"
                    "window.__xcDiag.gamepad(0, true, 0, 16000, 0, 0, 0, 0, 0, false);"
                    "window.__xcDiag.gamepad(0, true, 0, 0, 0, 0, 0, 0, 0, false);"
                    "return true;"
                    "})()",
                    timeout=remaining_timeout(),
                )
                cdp.pump_events(remaining_timeout(0.8))
                post_state, post_exc = cdp.evaluate("window.__xcDiag.state()", timeout=remaining_timeout())
                input_ok = (
                    exc is None
                    and alive_after_input is True
                    and post_exc is None
                    and isinstance(post_state, dict)
                    and bool(post_state.get("screen"))
                )
                record_check(
                    "input_injection_alive",
                    input_ok,
                    f"screen={post_state.get('screen') if isinstance(post_state, dict) else None}",
                )
                if isinstance(post_state, dict):
                    state = post_state

                if tour:
                    tour_screens = {}
                    home_wait_end = min(deadline, time.monotonic() + max(20.0, timeout * 0.6))
                    home_state = {}
                    while time.monotonic() < home_wait_end:
                        cdp.pump_events(remaining_timeout(0.5))
                        cur = _get_diag_state(cdp, timeout=remaining_timeout())
                        if (cur.get("screen") == "home"
                                and not cur.get("loading")
                                and (_count_actions_by_kind(cur, "title") > 0
                                     or _count_actions_by_kind(cur, "console") > 0)):
                            home_state = cur
                            break
                        if cur.get("screen") == "home":
                            home_state = cur
                    home_ready = (
                        home_state.get("screen") == "home"
                        and (_count_actions_by_kind(home_state, "title") > 0
                             or _count_actions_by_kind(home_state, "console") > 0)
                    )
                    record_check(
                        "tour_home_loaded",
                        home_ready,
                        f"screen={home_state.get('screen')} titles={_count_actions_by_kind(home_state, 'title')} "
                        f"consoles={_count_actions_by_kind(home_state, 'console')}",
                    )
                    # Let cover/hero artwork settle before capturing Home.
                    cdp.pump_events(remaining_timeout(2.5))
                    home_state = _get_diag_state(cdp, timeout=remaining_timeout())
                    home_png = cdp.capture_screenshot(timeout=remaining_timeout(20.0))
                    home_stats = analyze_png(home_png)
                    if save_screenshots:
                        p = Path(out_dir) / "home.png"
                        p.write_bytes(home_png)
                    tour_screens["home"] = {
                        "screen": home_state.get("screen"),
                        "titles_visible": _count_actions_by_kind(home_state, "title"),
                        "consoles_visible": _count_actions_by_kind(home_state, "console"),
                        "pixel_stats": home_stats,
                        "screenshot": str(Path(out_dir) / "home.png") if save_screenshots else None,
                    }

                    cdp.pump_events(remaining_timeout(1.0))
                    lib_state = _navigate_header_and_open(cdp, "nav:library", "library", deadline, remaining_timeout)
                    cdp.pump_events(remaining_timeout(2.5))
                    lib_state = _get_diag_state(cdp, timeout=remaining_timeout())
                    lib_png = cdp.capture_screenshot(timeout=remaining_timeout(20.0))
                    lib_stats = analyze_png(lib_png)
                    if save_screenshots:
                        (Path(out_dir) / "library.png").write_bytes(lib_png)
                    tour_screens["library"] = {
                        "screen": lib_state.get("screen"),
                        "search_results": lib_state.get("search_results", 0),
                        "titles_visible": _count_actions_by_kind(lib_state, "title"),
                        "pixel_stats": lib_stats,
                        "screenshot": str(Path(out_dir) / "library.png") if save_screenshots else None,
                    }
                    record_check("tour_library_screen", lib_state.get("screen") == "library",
                                 f"screen={lib_state.get('screen')} total={lib_state.get('search_results')}")

                    con_state = _open_screen_via_guide(cdp, "guide:consoles", "consoles", deadline, remaining_timeout)
                    cdp.pump_events(remaining_timeout(1.0))
                    con_state = _get_diag_state(cdp, timeout=remaining_timeout())
                    con_png = cdp.capture_screenshot(timeout=remaining_timeout(20.0))
                    con_stats = analyze_png(con_png)
                    if save_screenshots:
                        (Path(out_dir) / "consoles.png").write_bytes(con_png)
                    tour_screens["consoles"] = {
                        "screen": con_state.get("screen"),
                        "consoles_visible": _count_actions_by_kind(con_state, "console"),
                        "pixel_stats": con_stats,
                        "screenshot": str(Path(out_dir) / "consoles.png") if save_screenshots else None,
                    }
                    record_check("tour_consoles_screen", con_state.get("screen") == "consoles",
                                 f"screen={con_state.get('screen')} consoles={_count_actions_by_kind(con_state, 'console')}")

                    set_state = _open_screen_via_guide(cdp, "guide:settings", "settings", deadline, remaining_timeout)
                    cdp.pump_events(remaining_timeout(0.8))
                    set_state = _get_diag_state(cdp, timeout=remaining_timeout())
                    set_png = cdp.capture_screenshot(timeout=remaining_timeout(20.0))
                    set_stats = analyze_png(set_png)
                    if save_screenshots:
                        (Path(out_dir) / "settings.png").write_bytes(set_png)
                    tour_screens["settings"] = {
                        "screen": set_state.get("screen"),
                        "pixel_stats": set_stats,
                        "screenshot": str(Path(out_dir) / "settings.png") if save_screenshots else None,
                    }
                    record_check("tour_settings_screen", set_state.get("screen") == "settings",
                                 f"screen={set_state.get('screen')}")
                    tour_info = {
                        "screens": tour_screens,
                        "home_titles_visible": tour_screens["home"]["titles_visible"],
                        "home_consoles_visible": tour_screens["home"]["consoles_visible"],
                        "library_titles_total": tour_screens["library"]["search_results"],
                        "consoles_visible": tour_screens["consoles"]["consoles_visible"],
                    }
                    state = home_state
        else:
            # Release mode: verify debug hooks and state export are completely gated off.
            ready = False
            while time.monotonic() < deadline:
                cdp.pump_events(remaining_timeout(0.25))
                if wasm_aborts:
                    break
                val, exc = cdp.evaluate(
                    "Boolean(window.__xcTizenShim && window.__xcTizenShim.registeredKeys.length > 0 && "
                    "window.Module && typeof window.Module._xc_tizen_debug_state === 'function')",
                    timeout=remaining_timeout(),
                )
                if exc is None and val is True:
                    ready = True
                    break
            cdp.pump_events(remaining_timeout(2.0))
            gate_info, gate_exc = cdp.evaluate(
                "(function(){"
                "var debugRequested = window.__xcDebugRequested;"
                "var hasDiag = typeof window.__xcDiag !== 'undefined';"
                "var hasSeed = typeof window.__xcSeedFiles !== 'undefined';"
                "var hasProxy = typeof window.__xcHttpProxy !== 'undefined';"
                "var stateBefore = typeof window.__xcDiagState;"
                "var exported = Boolean(window.Module && typeof window.Module._xc_tizen_debug_state === 'function');"
                "if (exported) { window.Module._xc_tizen_debug_state(); }"
                "var stateAfter = typeof window.__xcDiagState;"
                "var s = window.__xcTizenShim || {registeredKeys: [], rejectedKeys: []};"
                "return {"
                "debugRequested: debugRequested,"
                "hasDiag: hasDiag,"
                "hasSeed: hasSeed,"
                "hasProxy: hasProxy,"
                "stateBefore: stateBefore,"
                "stateAfter: stateAfter,"
                "exported: exported,"
                "registered: s.registeredKeys.slice(),"
                "rejected: s.rejectedKeys.slice()"
                "};"
                "})()",
                timeout=remaining_timeout(),
            )
            record_check("release_wasm_ready", ready, "module booted and registered Tizen keys" if ready else "timed out")
            g = gate_info or {}
            record_check(
                "release_debug_requested_false",
                gate_exc is None and g.get("debugRequested") is False,
                f"value={g.get('debugRequested')!r}",
            )
            record_check(
                "release_diag_undefined",
                gate_exc is None and g.get("hasDiag") is False and g.get("hasSeed") is False and g.get("hasProxy") is False,
                f"hasDiag={g.get('hasDiag')!r} hasSeed={g.get('hasSeed')!r} hasProxy={g.get('hasProxy')!r}",
            )
            record_check(
                "release_debug_state_gated",
                gate_exc is None and g.get("stateBefore") == "undefined" and g.get("stateAfter") == "undefined",
                f"exported={g.get('exported')} before={g.get('stateBefore')} after={g.get('stateAfter')}",
            )
            registered = set(g.get("registered", []))
            mandatory_hit = sorted(registered & set(MANDATORY_TIZEN_KEYS))
            record_check(
                "optional_keys_only",
                bool(registered) and not mandatory_hit and not g.get("rejected"),
                f"registered={len(registered)} mandatory_hit={mandatory_hit} rejected={g.get('rejected')}",
            )
            png = cdp.capture_screenshot(timeout=remaining_timeout(20.0))
            pixel_stats = analyze_png(png)
            record_check(
                "webgl_screenshot_non_blank",
                pixel_stats["non_blank"],
                f"distinct={pixel_stats['distinct_colors']} std={pixel_stats['luma_std']}",
            )
            if save_screenshots:
                screenshot_path = str(Path(out_dir) / f"tizen-{tizen_version}-release.png")
                Path(screenshot_path).write_bytes(png)

        # The live WebGL backbuffer must carry alpha so ui_.clear({0,0,0,0}) reveals the hardware EMSS
        # video plane. Read the context SDL already created: getContext() on a fresh canvas would
        # default to alpha:true and hide a regression.
        gl_attrs, gl_exc = cdp.evaluate(
            "(function(){"
            "var gl = window.Module && window.Module.ctx;"
            "var c = document.getElementById('canvas');"
            "if (!gl || !gl.getContextAttributes) return {error: 'no live WebGL context'};"
            "return {sameCanvas: gl.canvas === c, alpha: gl.getContextAttributes().alpha};"
            "})()",
            timeout=remaining_timeout(),
        )
        gl_attrs = gl_attrs or {}
        record_check(
            "webgl_backbuffer_alpha",
            gl_exc is None and gl_attrs.get("sameCanvas") is True and gl_attrs.get("alpha") is True,
            f"alpha={gl_attrs.get('alpha')!r} sameCanvas={gl_attrs.get('sameCanvas')!r} "
            f"error={gl_attrs.get('error')!r}",
        )

        rem = deadline - time.monotonic()
        if rem > 0:
            cdp.pump_events(min(0.3, rem))
        _check_emss_violations(cdp, "emss_zero_violations", record_check, remaining_timeout(5.0))
        record_check("zero_js_exceptions", not exceptions, f"count={len(exceptions)}")
        record_check("zero_wasm_aborts", not wasm_aborts, f"count={len(wasm_aborts)}")
        record_check("zero_tizentvwasm_errors", not tizentvwasm_errors, f"count={len(tizentvwasm_errors)}")
    except Exception as exc:
        errors.append(f"runner_error: {exc}")
        if not sanitize_output:
            console_lines.append(f"[{tizen_version}/{mode}] runner_error: {exc}")
    finally:
        if cdp is not None:
            cdp.close()
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3.0)
        shutil.rmtree(profile_dir, ignore_errors=True)

    ok = not errors and all(c["ok"] for c in checks)
    return {
        "tizen_version": tizen_version,
        "mode": mode,
        "url": target_url,
        "ok": ok,
        "elapsed_sec": round(time.monotonic() - started, 3),
        "checks": checks,
        "state": _sanitize_state_for_summary(state) if sanitize_output else state,
        "tour": tour_info,
        "pixel_stats": pixel_stats,
        "canvas_pixel_stats": canvas_pixel_stats,
        "screenshot": screenshot_path,
        "canvas_screenshot": canvas_screenshot_path,
        "exceptions": exceptions if not sanitize_output else [],
        "exceptions_count": len(exceptions),
        "wasm_aborts": wasm_aborts if not sanitize_output else [],
        "wasm_aborts_count": len(wasm_aborts),
        "tizentvwasm_errors_count": len(tizentvwasm_errors),
        "errors": errors,
        "console_lines": console_lines,
    }


def build_parser():
    parser = argparse.ArgumentParser(
        description="Deterministic headless Chromium E2E runner for OpenXCloud Tizen .wgt"
    )
    parser.add_argument("--wgt", help="Path to signed .wgt (default: newest native-app/dist/OpenXCloud_*_tizen.wgt)")
    parser.add_argument("--tizen-version", default="5.5", help="Simulated Tizen platform version (default: 5.5)")
    parser.add_argument("--all-versions", action="store_true", help="Run both Tizen 5.5 and 6.5")
    parser.add_argument("--out", help="Output directory (default: .local/e2e-tizen/<timestamp>)")
    shot_group = parser.add_mutually_exclusive_group()
    shot_group.add_argument("--screenshots", action="store_true", help="Save PNG screenshots under --out")
    shot_group.add_argument("--assert-only", "--no-screenshots", dest="assert_only", action="store_true",
                            help="Run assertions without saving PNG screenshot files")
    parser.add_argument("--validate", action="store_true", help="Validate the .wgt archive and exit")
    parser.add_argument("--dry-run", action="store_true", help="Validate and print execution plan without Chromium")
    parser.add_argument("--timeout", type=float, default=60.0, help="Per-case timeout in seconds (default: 60)")
    parser.add_argument("--chromium", help="Explicit Chromium executable path")
    parser.add_argument("--seed-conf", help="Debug-only directory with conf files (tokens.json, settings.json, cache/*)")
    parser.add_argument("--live-auth", action="store_true", help="Enable allowlisted local HTTPS proxy in debug mode")
    parser.add_argument("--tour", action="store_true", help="Capture Home, Library, Consoles, Settings tour in debug mode")
    parser.add_argument("--debug", action="store_true", help="Run debug mode only (skip release-gating run)")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.timeout <= 0:
        print("e2e_tizen: --timeout must be positive", file=sys.stderr)
        return 2

    seed_entries = None
    if args.seed_conf:
        try:
            seed_entries = load_seed_conf(args.seed_conf)
        except (OSError, ValueError) as exc:
            print(f"e2e_tizen: invalid --seed-conf: {exc}", file=sys.stderr)
            return 2

    repo_root = Path(__file__).resolve().parents[2]
    wgt_path = Path(args.wgt) if args.wgt else find_default_wgt(repo_root / "dist")
    if wgt_path is None:
        print(
            f"e2e_tizen: no signed .wgt found under {repo_root / 'dist'}; build with release/scripts/build-tizen.sh or pass --wgt",
            file=sys.stderr,
        )
        return 1

    try:
        wgt_meta = validate_wgt(wgt_path)
    except (OSError, ValueError) as exc:
        print(f"e2e_tizen: invalid WGT: {exc}", file=sys.stderr)
        return 2

    if args.validate:
        print(json.dumps(wgt_meta, indent=2, sort_keys=True))
        return 0

    versions = list(DEFAULT_VERSIONS) if args.all_versions else [str(args.tizen_version)]
    modes = ["debug"] if args.debug else ["debug", "release"]
    save_screenshots = bool(args.screenshots) and not bool(args.assert_only)
    sanitize_run = bool(args.tour or seed_entries or args.live_auth)
    timestamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    out_dir = Path(args.out) if args.out else (repo_root / ".local" / "e2e-tizen" / timestamp)

    if args.dry_run:
        plan = {
            "wgt": wgt_meta,
            "versions": versions,
            "modes": modes,
            "save_screenshots": save_screenshots,
            "live_auth": bool(args.live_auth),
            "seed_conf_count": len(seed_entries) if seed_entries else 0,
            "tour": bool(args.tour),
            "timeout": args.timeout,
            "out_dir": str(out_dir),
        }
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0

    chromium = find_chromium(args.chromium)
    out_dir.mkdir(parents=True, exist_ok=True)
    if seed_entries or args.live_auth:
        os.chmod(out_dir, 0o700)
    extract_dir = tempfile.mkdtemp(prefix="xc-tizen-wgt-")
    run_started = time.monotonic()
    runs = []
    all_console = []
    proxy_stats = None
    prev_sigterm = signal.getsignal(signal.SIGTERM)

    def _handle_sigterm(signum, frame):
        raise SystemExit(143)

    signal.signal(signal.SIGTERM, _handle_sigterm)
    try:
        extract_wgt(wgt_path, extract_dir)
        with WidgetServer(extract_dir, live_auth=bool(args.live_auth)) as server:
            for ver in versions:
                for mode in modes:
                    print(f"== tizen {ver} ({mode})", flush=True)
                    result = run_single_case(
                        chromium=chromium,
                        base_url=server.base_url,
                        tizen_version=ver,
                        mode=mode,
                        timeout=args.timeout,
                        out_dir=out_dir,
                        save_screenshots=save_screenshots,
                        seed_entries=seed_entries if mode == "debug" else None,
                        proxy_url=server.proxy_url if mode == "debug" else None,
                        tour=bool(args.tour) and mode == "debug",
                    )
                    if mode == "debug" and not args.tour and not seed_entries and not args.live_auth:
                        reg = run_freeze_regression_checks(
                            chromium=chromium,
                            extract_dir=extract_dir,
                            tizen_version=ver,
                            timeout=args.timeout,
                        )
                        result["checks"].extend(reg["checks"])
                        result["errors"].extend(reg["errors"])
                        result["exceptions"].extend(reg["exceptions"])
                        result["exceptions_count"] += len(reg["exceptions"])
                        result["wasm_aborts"].extend(reg["wasm_aborts"])
                        result["wasm_aborts_count"] += len(reg["wasm_aborts"])
                        result["console_lines"].extend(reg["console_lines"])
                        result["ok"] = (not result["errors"]) and all(c["ok"] for c in result["checks"])
                    all_console.extend(result.pop("console_lines"))
                    runs.append(result)
                    status = "PASS" if result["ok"] else "FAIL"
                    print(f"   {status} ({result['elapsed_sec']:.2f}s)", flush=True)
                    for check in result["checks"]:
                        if not check["ok"]:
                            print(f"   - FAIL {check['name']}: {check['detail']}", flush=True)
                    for err in result["errors"]:
                        if err.startswith("runner_error:"):
                            print(f"   - {err}", flush=True)
            if server.proxy_state is not None:
                proxy_stats = server.proxy_state.snapshot()
    finally:
        signal.signal(signal.SIGTERM, prev_sigterm)
        shutil.rmtree(extract_dir, ignore_errors=True)

    overall_ok = all(r["ok"] for r in runs)
    summary = {
        "ok": overall_ok,
        "elapsed_sec": round(time.monotonic() - run_started, 3),
        "wgt": wgt_meta,
        "versions": versions,
        "modes": modes,
        "save_screenshots": save_screenshots,
        "live_auth": bool(args.live_auth),
        "tour": bool(args.tour),
        "proxy": proxy_stats,
        "out_dir": str(out_dir),
        "runs": runs,
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    if not sanitize_run:
        (out_dir / "console.log").write_text("\n".join(all_console) + "\n", encoding="utf-8")
    print(f"artifacts: {out_dir}")
    print(f"Tizen E2E result: {'PASS' if overall_ok else 'FAIL'} ({len(runs)} run(s), {summary['elapsed_sec']:.2f}s)")
    return 0 if overall_ok else 1


if __name__ == "__main__":
    sys.exit(main())
