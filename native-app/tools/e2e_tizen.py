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
import http.server
import json
import math
import os
import shutil
import signal
import socket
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
    def __init__(self, *args, directory=None, **kwargs):
        super().__init__(*args, directory=directory, **kwargs)

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def guess_type(self, path):
        suffix = Path(path.split("?", 1)[0].split("#", 1)[0]).suffix.lower()
        if suffix in MIME_TYPES:
            return MIME_TYPES[suffix]
        return super().guess_type(path)

    def log_message(self, format, *args):
        return


class WidgetServer:
    """Local 127.0.0.1 HTTP server with strict COOP/COEP headers for WASM pthreads."""

    def __init__(self, directory, port=0):
        self.directory = str(Path(directory).resolve())
        self.requested_port = port
        self._server = None
        self._thread = None
        self.port = None

    @property
    def base_url(self):
        return f"http://127.0.0.1:{self.port}"

    def start(self):
        directory = self.directory

        def handler(*args, **kwargs):
            return _WidgetRequestHandler(*args, directory=directory, **kwargs)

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
        exitCalls: []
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

    function MockElementaryMediaTrack() {{}}
    Object.defineProperty(MockElementaryMediaTrack.prototype, 'sessionId', {{
        get: function () {{ return 0; }},
        configurable: true
    }});

    function MockElementaryMediaStreamSource(latencyMode, renderingMode) {{
        this.latencyMode = latencyMode;
        this.renderingMode = renderingMode;
        this.readyState = 'closed';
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
    MockElementaryMediaStreamSource.prototype.open = function (done) {{
        this.readyState = 'open';
        if (typeof done === 'function') done();
    }};
    MockElementaryMediaStreamSource.prototype.close = function (done) {{
        this.readyState = 'closed';
        if (typeof done === 'function') done();
    }};
    MockElementaryMediaStreamSource.prototype.addTrack = function () {{
        return new MockElementaryMediaTrack();
    }};
    MockElementaryMediaStreamSource.prototype.removeTrack = function () {{}};
    MockElementaryMediaStreamSource.prototype.destroy = function () {{
        this.readyState = 'closed';
    }};

    if (typeof window.URL !== 'undefined' && typeof window.URL.createObjectURL === 'function') {{
        var nativeCreateObjectURL = window.URL.createObjectURL.bind(window.URL);
        window.URL.createObjectURL = function (obj) {{
            if (obj instanceof MockElementaryMediaStreamSource) {{
                return nativeCreateObjectURL(new Blob([], {{ type: 'application/octet-stream' }}));
            }}
            return nativeCreateObjectURL(obj);
        }};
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
        ElementaryMediaTrack: MockElementaryMediaTrack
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


def run_single_case(chromium, base_url, tizen_version, mode, timeout, out_dir, save_screenshots):
    """Run one headless Chromium verification case (version x debug/release)."""
    started = time.monotonic()
    deadline = started + timeout
    profile_dir = tempfile.mkdtemp(prefix=f"xc-tizen-prof-{tizen_version}-{mode}-")
    target_url = f"{base_url}/index.html?xc_debug=1" if mode == "debug" else f"{base_url}/index.html"
    checks = []
    console_lines = []
    exceptions = []
    wasm_aborts = []
    errors = []
    state = None
    pixel_stats = None
    canvas_pixel_stats = None
    screenshot_path = None
    canvas_screenshot_path = None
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
        console_lines.append(f"[{tizen_version}/{mode}] {level}: {text}")
        if level == "exception":
            exceptions.append(text)
            if _is_wasm_abort(text):
                wasm_aborts.append(text)
            return
        if _is_wasm_abort(text):
            wasm_aborts.append(text)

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
        cdp.send("Page.navigate", {"url": target_url}, timeout=remaining_timeout())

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
                "var stateBefore = typeof window.__xcDiagState;"
                "var exported = Boolean(window.Module && typeof window.Module._xc_tizen_debug_state === 'function');"
                "if (exported) { window.Module._xc_tizen_debug_state(); }"
                "var stateAfter = typeof window.__xcDiagState;"
                "var s = window.__xcTizenShim || {registeredKeys: [], rejectedKeys: []};"
                "return {"
                "debugRequested: debugRequested,"
                "hasDiag: hasDiag,"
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
                gate_exc is None and g.get("hasDiag") is False,
                f"hasDiag={g.get('hasDiag')!r}",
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

        rem = deadline - time.monotonic()
        if rem > 0:
            cdp.pump_events(min(0.3, rem))
        record_check("zero_js_exceptions", not exceptions, f"count={len(exceptions)}")
        record_check("zero_wasm_aborts", not wasm_aborts, f"count={len(wasm_aborts)}")
    except Exception as exc:
        errors.append(f"runner_error: {exc}")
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
        "state": state,
        "pixel_stats": pixel_stats,
        "canvas_pixel_stats": canvas_pixel_stats,
        "screenshot": screenshot_path,
        "canvas_screenshot": canvas_screenshot_path,
        "exceptions": exceptions,
        "wasm_aborts": wasm_aborts,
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
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.timeout <= 0:
        print("e2e_tizen: --timeout must be positive", file=sys.stderr)
        return 2

    native_app = Path(__file__).resolve().parent.parent
    repo_root = native_app.parent
    wgt_path = Path(args.wgt) if args.wgt else find_default_wgt(native_app / "dist")
    if wgt_path is None:
        print(
            f"e2e_tizen: no signed .wgt found under {native_app / 'dist'}; build with tools/build-tizen.sh or pass --wgt",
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
    modes = ["debug", "release"]
    save_screenshots = bool(args.screenshots) and not bool(args.assert_only)
    timestamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    out_dir = Path(args.out) if args.out else (repo_root / ".local" / "e2e-tizen" / timestamp)

    if args.dry_run:
        plan = {
            "wgt": wgt_meta,
            "versions": versions,
            "modes": modes,
            "save_screenshots": save_screenshots,
            "timeout": args.timeout,
            "out_dir": str(out_dir),
        }
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0

    chromium = find_chromium(args.chromium)
    out_dir.mkdir(parents=True, exist_ok=True)
    extract_dir = tempfile.mkdtemp(prefix="xc-tizen-wgt-")
    run_started = time.monotonic()
    runs = []
    all_console = []
    prev_sigterm = signal.getsignal(signal.SIGTERM)

    def _handle_sigterm(signum, frame):
        raise SystemExit(143)

    signal.signal(signal.SIGTERM, _handle_sigterm)
    try:
        extract_wgt(wgt_path, extract_dir)
        with WidgetServer(extract_dir) as server:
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
                    )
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
        "out_dir": str(out_dir),
        "runs": runs,
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    (out_dir / "console.log").write_text("\n".join(all_console) + "\n", encoding="utf-8")
    print(f"artifacts: {out_dir}")
    print(f"Tizen E2E result: {'PASS' if overall_ok else 'FAIL'} ({len(runs)} run(s), {summary['elapsed_sec']:.2f}s)")
    return 0 if overall_ok else 1


if __name__ == "__main__":
    sys.exit(main())
