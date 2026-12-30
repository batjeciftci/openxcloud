#!/usr/bin/env python3
"""Containerized KVM-accelerated Android TV Emulator E2E runner.

Validates OpenXCloud Android APKs statically (zip safety, native ABIs, assets,
AndroidManifest Leanback/security metadata via aapt2) and runs headless E2E
verification inside a 1920x1080 Android TV AVD via adb.
"""
import argparse
import hashlib
import json
import math
import os
import re
import shutil
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
import zlib
from pathlib import Path

APP_ID = "io.github.batjeciftci.openxcloud"
MAIN_ACTIVITY = f"{APP_ID}/.OpenXCloudActivity"
MIN_SDK_MAX = 21
DIAG_PORT_DEFAULT = 19847
TV_WIDTH = 1920
TV_HEIGHT = 1080

REQUIRED_ABIS = ("armeabi-v7a", "arm64-v8a", "x86_64")
REQUIRED_ASSETS = (
    "assets/ca-certificates.crt",
    "assets/logo.png",
    "assets/fonts/DejaVuSans.ttf",
)

SEED_ALLOWED_FILES = (
    "tokens.json",
    "settings.json",
    "cache/startup.json",
    "cache/startup-avatar.bin",
)
MAX_SEED_FILE_BYTES = 4 * 1024 * 1024

CRASH_MARKERS = (
    "FATAL EXCEPTION",
    f"ANR in {APP_ID}",
    "Fatal signal ",
    "SIGSEGV",
    "SIGABRT",
)

KEY_DPAD_UP = 19
KEY_DPAD_DOWN = 20
KEY_DPAD_LEFT = 21
KEY_DPAD_RIGHT = 22
KEY_DPAD_CENTER = 23
KEY_BACK = 4
KEY_MENU = 82
KEY_INFO = 165
KEY_WAKEUP = 224
KEY_HOME = 3

NAV_ORDER = (
    "nav:guide",
    "nav:home",
    "nav:library",
    "nav:search",
    "nav:consoles",
    "nav:controllers",
    "nav:profile",
)

_SECRET_RE = re.compile(
    r'(?i)(bearer\s+[A-Za-z0-9._\-]+|eyJ[A-Za-z0-9_\-]{10,}\.[A-Za-z0-9_\-]+\.[A-Za-z0-9_\-]*|'
    r'"(?:access_token|refresh_token|id_token|xbl_token|user_hash|token|password|code)"\s*:\s*"[^"]*")'
)


def redact_text(text):
    """Mask bearer tokens, JWTs and JSON token fields before storing logs or summaries."""
    if not isinstance(text, str):
        return ""
    return _SECRET_RE.sub("[REDACTED]", text)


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


def find_aapt2(explicit=None):
    if explicit:
        path = shutil.which(explicit) or explicit
        if Path(path).is_file():
            return str(path)
        raise RuntimeError(f"aapt2 binary not found: {explicit}")
    found = shutil.which("aapt2")
    if found:
        return found
    for env_key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        root = os.environ.get(env_key)
        if not root:
            continue
        bt = Path(root) / "build-tools"
        if bt.is_dir():
            candidates = sorted(bt.glob("*/aapt2"), reverse=True)
            if candidates:
                return str(candidates[0])
    return None


def find_adb(explicit=None):
    if explicit:
        path = shutil.which(explicit) or explicit
        if Path(path).is_file():
            return str(path)
        raise RuntimeError(f"adb binary not found: {explicit}")
    found = shutil.which("adb")
    if found:
        return found
    for env_key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        root = os.environ.get(env_key)
        if root:
            cand = Path(root) / "platform-tools" / "adb"
            if cand.is_file():
                return str(cand)
    raise RuntimeError("adb binary not found")


def find_emulator(explicit=None):
    if explicit:
        path = shutil.which(explicit) or explicit
        if Path(path).is_file():
            return str(path)
        raise RuntimeError(f"emulator binary not found: {explicit}")
    found = shutil.which("emulator")
    if found:
        return found
    for env_key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        root = os.environ.get(env_key)
        if root:
            cand = Path(root) / "emulator" / "emulator"
            if cand.is_file():
                return str(cand)
    raise RuntimeError("emulator binary not found")


def parse_aapt2_badging(text):
    """Extract package, version, sdk, banner, launcher and debuggable metadata from aapt2 badging."""
    meta = {
        "package": "",
        "version_name": "",
        "version_code": "",
        "min_sdk": None,
        "debuggable": False,
        "has_launcher": False,
        "has_leanback_launcher": False,
        "has_banner": False,
    }
    pkg_m = re.search(
        r"^package:\s+name='([^']*)'\s+versionCode='([^']*)'\s+versionName='([^']*)'",
        text,
        re.MULTILINE,
    )
    if pkg_m:
        meta["package"] = pkg_m.group(1)
        meta["version_code"] = pkg_m.group(2)
        meta["version_name"] = pkg_m.group(3)
    sdk_m = re.search(r"^(?:minSdkVersion|sdkVersion):'(\d+)'", text, re.MULTILINE)
    if sdk_m:
        meta["min_sdk"] = int(sdk_m.group(1))
    if re.search(r"^application-debuggable\b", text, re.MULTILINE):
        meta["debuggable"] = True
    if re.search(r"^launchable-activity:", text, re.MULTILINE):
        meta["has_launcher"] = True
    if re.search(r"^leanback-launchable-activity:", text, re.MULTILINE):
        meta["has_leanback_launcher"] = True
    if re.search(r"^application:.*\bbanner='[^']+'", text, re.MULTILINE):
        meta["has_banner"] = True
    return meta


def parse_aapt2_manifest_xmltree(text):
    """Extract allowBackup, debuggable, banner, launcher and AAOS metadata from aapt2 xmltree output."""
    info = {
        "allow_backup": None,
        "debuggable": None,
        "has_banner": False,
        "has_launcher": False,
        "has_leanback_launcher": False,
        "has_tv_banner_ref": False,
        "has_automotive_meta": False,
        "distraction_optimized": None,
    }
    backup_m = re.search(
        r"allowBackup(?:\(0x[0-9a-fA-F]+\))?=(?:false|true|\(type 0x12\)(0x[0-9a-fA-F]+))",
        text,
    )
    if backup_m:
        raw = backup_m.group(0)
        if raw.endswith("false") or raw.endswith("0x0"):
            info["allow_backup"] = False
        else:
            info["allow_backup"] = True
    dbg_m = re.search(
        r"debuggable(?:\(0x[0-9a-fA-F]+\))?=(?:false|true|\(type 0x12\)(0x[0-9a-fA-F]+))",
        text,
    )
    if dbg_m:
        raw = dbg_m.group(0)
        if raw.endswith("false") or raw.endswith("0x0"):
            info["debuggable"] = False
        else:
            info["debuggable"] = True
    if re.search(r":banner(?:\(0x[0-9a-fA-F]+\))?=", text):
        info["has_banner"] = True
    if "tv_banner" in text:
        info["has_tv_banner_ref"] = True
    if "android.intent.category.LAUNCHER" in text:
        info["has_launcher"] = True
    if "android.intent.category.LEANBACK_LAUNCHER" in text:
        info["has_leanback_launcher"] = True
    if "com.android.automotive" in text:
        info["has_automotive_meta"] = True
    dist_m = re.search(
        r'distractionOptimized"[^\n]*\n\s*A:[^\n]*value(?:\(0x[0-9a-fA-F]+\))?='
        r"(?:false|true|\(type 0x12\)(0x[0-9a-fA-F]+))",
        text,
    )
    if dist_m:
        raw = dist_m.group(0)
        if raw.endswith("false") or raw.endswith("0x0"):
            info["distraction_optimized"] = False
        else:
            info["distraction_optimized"] = True
    return info


def validate_apk(apk_path, expect_debuggable=None, aapt2_bin=None, cmd_runner=None, profile="tv"):
    """Validate APK zip structure, native ABIs, required assets and AndroidManifest metadata."""
    path = Path(apk_path)
    if not path.is_file():
        raise ValueError(f"APK not found: {path}")
    errors = []
    try:
        with zipfile.ZipFile(path, "r") as zf:
            infos = zf.infolist()
            if not infos:
                raise ValueError("APK archive is empty")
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
    except zipfile.BadZipFile as exc:
        raise ValueError(f"invalid APK zip archive: {exc}") from exc

    if "AndroidManifest.xml" not in files:
        errors.append("missing AndroidManifest.xml")

    present_assets = [a for a in REQUIRED_ASSETS if a in files]
    missing_assets = [a for a in REQUIRED_ASSETS if a not in files]
    if missing_assets:
        errors.append(f"missing required asset(s): {', '.join(missing_assets)}")

    present_abis = []
    for abi in REQUIRED_ABIS:
        prefix = f"lib/{abi}/"
        if any(name.startswith(prefix) and name.endswith(".so") for name in files):
            present_abis.append(abi)
    missing_abis = [a for a in REQUIRED_ABIS if a not in present_abis]
    if missing_abis:
        errors.append(f"missing native ABI(s): {', '.join(missing_abis)}")

    has_tv_banner_res = any(
        re.match(r"^res/[^/]*drawable[^/]*/tv_banner\.[a-zA-Z0-9]+$", name)
        for name in files
    )
    has_automotive_desc = "res/xml/automotive_app_desc.xml" in files

    runner = cmd_runner if cmd_runner is not None else (
        lambda cmd: subprocess.run(cmd, capture_output=True, text=True, check=False)
    )
    aapt2 = aapt2_bin if aapt2_bin is not None else find_aapt2()
    manifest_meta = None
    if aapt2:
        badging_res = runner([aapt2, "dump", "badging", str(path)])
        if badging_res.returncode != 0:
            errors.append(f"aapt2 dump badging failed: {(badging_res.stderr or badging_res.stdout).strip()[:200]}")
        else:
            badging = parse_aapt2_badging(badging_res.stdout)
            xml_res = runner([aapt2, "dump", "xmltree", str(path), "--file", "AndroidManifest.xml"])
            xml_info = parse_aapt2_manifest_xmltree(xml_res.stdout) if xml_res.returncode == 0 else {
                "allow_backup": None,
                "debuggable": None,
                "has_banner": False,
                "has_launcher": False,
                "has_leanback_launcher": False,
                "has_tv_banner_ref": False,
                "has_automotive_meta": False,
                "distraction_optimized": None,
            }
            debuggable = bool(badging["debuggable"] or xml_info["debuggable"] is True)
            has_launcher = bool(badging["has_launcher"] or xml_info["has_launcher"])
            has_leanback = bool(badging["has_leanback_launcher"] or xml_info["has_leanback_launcher"])
            has_banner = bool(badging["has_banner"] or xml_info["has_banner"] or has_tv_banner_res)
            manifest_meta = {
                "package": badging["package"],
                "version_name": badging["version_name"],
                "version_code": badging["version_code"],
                "min_sdk": badging["min_sdk"],
                "debuggable": debuggable,
                "allow_backup": xml_info["allow_backup"],
                "has_launcher": has_launcher,
                "has_leanback_launcher": has_leanback,
                "has_banner": has_banner,
                "has_automotive_meta": xml_info["has_automotive_meta"],
                "has_automotive_desc": has_automotive_desc,
                "distraction_optimized": xml_info["distraction_optimized"],
            }
            if badging["package"] != APP_ID:
                errors.append(f"unexpected package {badging['package']!r}, expected {APP_ID!r}")
            if not badging["version_name"]:
                errors.append("missing versionName")
            if badging["min_sdk"] is None or badging["min_sdk"] > MIN_SDK_MAX:
                errors.append(f"minSdkVersion must be <= {MIN_SDK_MAX}, got {badging['min_sdk']!r}")
            if not has_leanback:
                errors.append("missing LEANBACK_LAUNCHER intent category")
            if not has_launcher:
                errors.append("missing LAUNCHER intent category")
            if not has_banner:
                errors.append("missing tv_banner / application banner")
            if xml_info["allow_backup"] is not False:
                errors.append(f"android:allowBackup must be false, got {xml_info['allow_backup']!r}")
            if xml_info["distraction_optimized"] is True:
                errors.append("distractionOptimized must never be true for parked-only AAOS apps")
            if profile == "automotive":
                if not has_automotive_desc:
                    errors.append("missing res/xml/automotive_app_desc.xml for automotive profile")
                if not xml_info["has_automotive_meta"]:
                    errors.append("missing com.android.automotive metadata for automotive profile")
                if xml_info["distraction_optimized"] is not False:
                    errors.append(
                        f"distractionOptimized must be false for automotive profile, got {xml_info['distraction_optimized']!r}"
                    )
            if expect_debuggable is True and not debuggable:
                errors.append("expected debuggable=true APK, got release (debuggable=false)")
            if expect_debuggable is False and debuggable:
                errors.append("expected release (debuggable=false) APK, got debuggable=true")
    else:
        errors.append("aapt2 not found (cannot verify AndroidManifest metadata)")

    if errors:
        raise ValueError("; ".join(errors))

    return {
        "path": str(path.resolve()),
        "size": path.stat().st_size,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "member_count": len(files),
        "abis": present_abis,
        "assets": present_assets,
        "has_tv_banner_res": has_tv_banner_res,
        "manifest": manifest_meta,
    }


def find_default_apk(dist_dir, debug=False):
    dist = Path(dist_dir)
    if not dist.is_dir():
        return None
    if debug:
        candidates = list(dist.glob("OpenXCloud_*_android-debug.apk"))
    else:
        candidates = [
            p for p in dist.glob("OpenXCloud_*_android.apk")
            if not p.name.endswith("_android-debug.apk")
        ]
    candidates.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    return candidates[0] if candidates else None


def load_seed_conf(seed_dir):
    """Validate and load allowlisted conf files without logging their contents."""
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
        entries.append((rel, data))
    return entries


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
            if color_type in (2, 6):
                r, g, b = row[idx], row[idx + 1], row[idx + 2]
            elif color_type in (0, 4):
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


def detect_logcat_crashes(logcat_text):
    """Return redacted fatal crash / ANR lines matching CRASH_MARKERS."""
    hits = []
    for line in (logcat_text or "").splitlines():
        if any(marker in line for marker in CRASH_MARKERS):
            hits.append(redact_text(line.strip())[:240])
            if len(hits) >= 20:
                break
    return hits


def _count_actions_by_kind(state, kind):
    actions = state.get("actions") if isinstance(state, dict) else None
    if not isinstance(actions, list):
        return 0
    return sum(1 for a in actions if isinstance(a, dict) and a.get("kind") == kind)


def sanitize_state_for_summary(state):
    """Return a PII-free subset of DiagnosticsLocal state (no names, emails, tags or IPs)."""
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
        "search_results": state.get("search_results"),
        "current_version": update.get("current_version"),
        "titles_visible": _count_actions_by_kind(state, "title"),
        "consoles_visible": _count_actions_by_kind(state, "console"),
    }


class DiagnosticsClient:
    """Minimal stdlib TCP client for DiagnosticsLocal (newline-delimited JSON)."""

    def __init__(self, host="127.0.0.1", port=DIAG_PORT_DEFAULT, timeout=5.0):
        self.host = host
        self.port = int(port)
        self.timeout = float(timeout)
        self._next_id = 1

    def call(self, cmd, timeout=None):
        req_id = self._next_id
        self._next_id += 1
        payload = (json.dumps({"id": req_id, "cmd": cmd}, separators=(",", ":")) + "\n").encode("utf-8")
        effective = self.timeout if timeout is None else max(0.2, float(timeout))
        with socket.create_connection((self.host, self.port), timeout=effective) as sock:
            sock.settimeout(effective)
            sock.sendall(payload)
            buf = bytearray()
            while b"\n" not in buf:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                buf.extend(chunk)
        if b"\n" not in buf:
            raise ConnectionError("diagnostics server closed connection without response")
        resp = json.loads(bytes(buf).split(b"\n", 1)[0].decode("utf-8"))
        if not isinstance(resp, dict) or not resp.get("ok"):
            raise RuntimeError(f"diagnostics error: {resp!r}")
        return resp

    def get_state(self, timeout=None):
        resp = self.call("state", timeout=timeout)
        state = resp.get("state")
        return state if isinstance(state, dict) else {}

    def probe_refused(self, timeout=1.5):
        """Return True iff the port refuses connections or speaks no DiagnosticsLocal protocol."""
        try:
            self.call("ping", timeout=timeout)
        except (OSError, ConnectionError, ValueError, RuntimeError):
            return True
        return False


def parse_wm_size(output):
    """Parse `adb shell wm size` output and return (width, height) preferring Override size."""
    override = re.search(r"Override size:\s*(\d+)x(\d+)", output or "")
    if override:
        return int(override.group(1)), int(override.group(2))
    physical = re.search(r"Physical size:\s*(\d+)x(\d+)", output or "")
    if physical:
        return int(physical.group(1)), int(physical.group(2))
    return None


def parse_dumpsys_overlay_display(output):
    """Return True if `dumpsys display` lists an active simulated overlay presentation display."""
    text = output or ""
    if re.search(r"\bOverlay #\d+\b", text):
        return True
    return bool(re.search(r"\bmOverlays:\s*size=[1-9]\d*\b", text))


def verify_overlay_presentation_display(adb):
    """Toggle simulated 1280x720 overlay presentation display and confirm zero activity crash."""
    overlay_seen = False
    alive_during = False
    alive_after = False
    try:
        adb.shell("settings", "put", "global", "overlay_display_devices", "1280x720/213",
                  timeout=10.0, check=False)
        time.sleep(1.5)
        dumpsys = adb.shell("dumpsys", "display", timeout=15.0, check=False).stdout
        overlay_seen = parse_dumpsys_overlay_display(dumpsys)
        pid_during = adb.shell("pidof", APP_ID, timeout=10.0, check=False).stdout.strip()
        alive_during = bool(pid_during)
    finally:
        adb.shell("settings", "delete", "global", "overlay_display_devices",
                  timeout=10.0, check=False)
        time.sleep(1.0)
    pid_after = adb.shell("pidof", APP_ID, timeout=10.0, check=False).stdout.strip()
    alive_after = bool(pid_after)
    return {
        "ok": alive_during and alive_after,
        "overlay_seen": overlay_seen,
        "alive_during": alive_during,
        "alive_after": alive_after,
    }


class AdbClient:
    """Thin adb subprocess wrapper scoped to one emulator serial."""

    def __init__(self, adb_bin, serial):
        self.adb = adb_bin
        self.serial = serial

    def run(self, *args, timeout=60.0, text=True, input_data=None, check=False):
        cmd = [self.adb, "-s", self.serial, *args]
        res = subprocess.run(
            cmd,
            input=input_data,
            capture_output=True,
            text=text,
            timeout=timeout,
            check=False,
        )
        if check and res.returncode != 0:
            err = res.stderr if text else res.stderr.decode("utf-8", "replace")
            raise RuntimeError(f"adb {' '.join(args[:4])} failed ({res.returncode}): {redact_text(err.strip()[:200])}")
        return res

    def shell(self, *args, timeout=30.0, check=False):
        return self.run("shell", *args, timeout=timeout, text=True, check=check)

    def keyevent(self, keycode, settle=0.4):
        self.shell("input", "keyevent", str(int(keycode)), timeout=10.0)
        if settle > 0:
            time.sleep(settle)

    def screencap_png(self, timeout=25.0):
        res = self.run("exec-out", "screencap", "-p", timeout=timeout, text=False, check=True)
        return res.stdout

    def seed_conf(self, package, seed_entries):
        """Copy allowlisted conf files into app-private files/conf via run-as without logging values."""
        # adb shell concatenates arguments with spaces before invoking device /system/bin/sh;
        # quote the inner sh -c script so && and redirections execute inside run-as.
        self.shell("run-as", package, "mkdir", "-p", "files/conf/cache", check=True)
        self.shell("run-as", package, "chmod", "700", "files/conf", "files/conf/cache", check=True)
        count = 0
        for rel, data in seed_entries:
            remote_path = f"files/conf/{rel}"
            parent_dir = str(Path(remote_path).parent).replace("\\", "/")
            inner = f"umask 077 && mkdir -p {parent_dir} && cat > {remote_path} && chmod 600 {remote_path}"
            # Pass raw bytes over stdin with `adb shell -T` so secrets never enter argv or logs.
            res = self.run(
                "shell", "-T", f"run-as {package} sh -c '{inner}'",
                timeout=30.0,
                text=False,
                input_data=data,
                check=True,
            )
            _ = res
            size_res = self.shell("run-as", package, "wc", "-c", remote_path, timeout=10.0, check=True)
            written = size_res.stdout.strip().split()[0] if size_res.stdout.strip() else ""
            if written != str(len(data)):
                raise RuntimeError(f"seed size mismatch for {rel}: expected {len(data)}, got {written!r}")
            count += 1
        return count

    def verify_run_as_rejected(self, package):
        """Return (ok, detail) confirming Android rejects run-as for a non-debuggable APK."""
        res = self.shell("run-as", package, "id", timeout=10.0, check=False)
        combined = ((res.stdout or "") + " " + (res.stderr or "")).strip()
        rejected = res.returncode != 0 or "not debuggable" in combined.lower()
        return rejected, f"rc={res.returncode} msg={redact_text(combined[:120])}"

    def forward_tcp(self, host_port, device_port):
        self.run("forward", f"tcp:{int(host_port)}", f"tcp:{int(device_port)}", timeout=10.0, check=True)

    def remove_forward_tcp(self, host_port):
        self.run("forward", "--remove", f"tcp:{int(host_port)}", timeout=10.0, check=False)


class EmulatorSession:
    """Manages lifecycle of a headless Android TV AVD."""

    def __init__(self, adb_bin, emulator_bin, avd, port=5554, gpu="swiftshader_indirect",
                 memory=2048, boot_timeout=180.0):
        self.adb_bin = adb_bin
        self.emulator_bin = emulator_bin
        self.avd = avd
        self.port = int(port)
        self.serial = f"emulator-{self.port}"
        self.gpu = gpu
        self.memory = int(memory)
        self.boot_timeout = float(boot_timeout)
        self.adb = AdbClient(adb_bin, self.serial)
        self.proc = None
        self.log_path = None
        self.boot_elapsed_sec = 0.0
        self.accel_mode = "auto"

    def start(self):
        started = time.monotonic()
        kvm = Path("/dev/kvm")
        self.accel_mode = "on" if (kvm.exists() and os.access(kvm, os.R_OK | os.W_OK)) else "auto"
        subprocess.run([self.adb_bin, "start-server"], capture_output=True, check=False, timeout=20.0)
        log_fd, log_path = tempfile.mkstemp(prefix="xc-android-emu-", suffix=".log")
        self.log_path = Path(log_path)
        cmd = [
            self.emulator_bin,
            "-avd", self.avd,
            "-port", str(self.port),
            "-no-window",
            "-no-audio",
            "-no-boot-anim",
            "-no-snapshot-save",
            "-gpu", self.gpu,
            "-memory", str(self.memory),
            "-accel", self.accel_mode,
        ]
        with os.fdopen(log_fd, "wb") as log_file:
            self.proc = subprocess.Popen(cmd, stdout=log_file, stderr=subprocess.STDOUT)

        deadline = started + self.boot_timeout
        booted = False
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                tail = ""
                if self.log_path and self.log_path.is_file():
                    tail = self.log_path.read_text(encoding="utf-8", errors="replace")[-1200:]
                raise RuntimeError(f"emulator exited early (rc={self.proc.returncode}): {tail}")
            res = self.adb.shell("getprop", "sys.boot_completed", timeout=10.0, check=False)
            if res.returncode == 0 and res.stdout.strip() == "1":
                booted = True
                break
            time.sleep(2.0)

        if not booted:
            raise TimeoutError(f"Android TV emulator {self.serial} did not finish booting in {self.boot_timeout}s")

        # Keep the display awake and disable system transitions for deterministic captures.
        for key in ("window_animation_scale", "transition_animation_scale", "animator_duration_scale"):
            self.adb.shell("settings", "put", "global", key, "0", timeout=10.0, check=False)
        self.adb.shell("settings", "put", "system", "screen_off_timeout", "1800000", timeout=10.0, check=False)
        self.adb.keyevent(KEY_WAKEUP, settle=1.0)
        self.boot_elapsed_sec = round(time.monotonic() - started, 3)
        return self

    def stop(self):
        if self.proc is not None:
            try:
                subprocess.run([self.adb_bin, "-s", self.serial, "emu", "kill"],
                               capture_output=True, timeout=10.0, check=False)
            except (OSError, subprocess.TimeoutExpired):
                pass
            if self.proc.poll() is None:
                try:
                    self.proc.wait(timeout=8.0)
                except subprocess.TimeoutExpired:
                    self.proc.terminate()
                    try:
                        self.proc.wait(timeout=5.0)
                    except subprocess.TimeoutExpired:
                        self.proc.kill()
                        self.proc.wait(timeout=3.0)
            self.proc = None
        if self.log_path is not None:
            try:
                self.log_path.unlink()
            except OSError:
                pass
            self.log_path = None

    def __enter__(self):
        return self.start()

    def __exit__(self, exc_type, exc, tb):
        self.stop()


def _has_modal(state):
    modal = state.get("modal") if isinstance(state, dict) else None
    return bool(modal) and modal != "none"


def _navigate_header_and_open(adb, diag, target_nav_id, target_screen, deadline):
    for _ in range(20):
        st = diag.get_state(timeout=5.0)
        if st.get("screen") == target_screen and not _has_modal(st):
            return st
        fid = (st.get("focus") or {}).get("id", "")
        if _has_modal(st):
            adb.keyevent(KEY_BACK, settle=0.45)
        elif fid == target_nav_id:
            adb.keyevent(KEY_DPAD_CENTER, settle=0.8)
            st2 = diag.get_state(timeout=5.0)
            if st2.get("screen") == target_screen:
                return st2
        elif fid in NAV_ORDER and target_nav_id in NAV_ORDER:
            key = KEY_DPAD_RIGHT if NAV_ORDER.index(target_nav_id) > NAV_ORDER.index(fid) else KEY_DPAD_LEFT
            adb.keyevent(key, settle=0.35)
        else:
            adb.keyevent(KEY_DPAD_UP, settle=0.45)
        if time.monotonic() >= deadline:
            break
    return diag.get_state(timeout=5.0)


GUIDE_LIST_ORDER = (
    "guide:profile",
    "guide:play",
    "guide:home",
    "guide:library",
    "guide:consoles",
    "guide:recent",
    "guide:search",
)

GUIDE_DOCK_ORDER = (
    "guide:controllers",
    "guide:settings",
    "guide:sign_out",
    "guide:quit",
)


def _open_guide(adb, diag, deadline):
    tried_menu_key = False
    for _ in range(16):
        st = diag.get_state(timeout=5.0)
        if st.get("modal") == "guide":
            return st
        if st.get("screen") == "game_detail":
            adb.keyevent(KEY_BACK, settle=0.6)
            continue
        if not tried_menu_key:
            tried_menu_key = True
            adb.keyevent(KEY_MENU, settle=0.45)
            st = diag.get_state(timeout=5.0)
            if st.get("modal") == "guide":
                return st
        # Navigate to nav:guide on the top shell header and confirm.
        fid = (st.get("focus") or {}).get("id", "")
        if fid == "nav:guide":
            adb.keyevent(KEY_DPAD_CENTER, settle=0.6)
        elif fid in NAV_ORDER:
            adb.keyevent(KEY_DPAD_LEFT, settle=0.3)
        else:
            adb.keyevent(KEY_DPAD_UP, settle=0.35)
        if time.monotonic() >= deadline:
            break
    return diag.get_state(timeout=5.0)


def _open_screen_via_guide(adb, diag, target_focus_id, target_screen, deadline):
    for _ in range(28):
        st = diag.get_state(timeout=5.0)
        if st.get("screen") == target_screen and not _has_modal(st):
            return st
        if st.get("modal") != "guide":
            _open_guide(adb, diag, deadline)
            continue
        fid = (st.get("focus") or {}).get("id", "")
        if fid == target_focus_id:
            adb.keyevent(KEY_DPAD_CENTER, settle=0.8)
        elif fid in GUIDE_DOCK_ORDER and target_focus_id in GUIDE_DOCK_ORDER:
            key = KEY_DPAD_RIGHT if GUIDE_DOCK_ORDER.index(target_focus_id) > GUIDE_DOCK_ORDER.index(fid) else KEY_DPAD_LEFT
            adb.keyevent(key, settle=0.35)
        elif fid in GUIDE_DOCK_ORDER:
            adb.keyevent(KEY_DPAD_UP, settle=0.35)
        elif fid in GUIDE_LIST_ORDER and target_focus_id in GUIDE_LIST_ORDER:
            key = KEY_DPAD_DOWN if GUIDE_LIST_ORDER.index(target_focus_id) > GUIDE_LIST_ORDER.index(fid) else KEY_DPAD_UP
            adb.keyevent(key, settle=0.35)
        else:
            adb.keyevent(KEY_DPAD_DOWN, settle=0.35)
        if time.monotonic() >= deadline:
            break
    return diag.get_state(timeout=5.0)


def _open_game_detail(adb, diag, deadline):
    for _ in range(16):
        st = diag.get_state(timeout=5.0)
        if st.get("screen") in ("detail", "game_detail", "title_detail"):
            return st
        focus = st.get("focus") or {}
        if focus.get("kind") == "title":
            adb.keyevent(KEY_DPAD_CENTER, settle=1.0)
            st2 = diag.get_state(timeout=5.0)
            if st2.get("screen") not in ("home", "library"):
                return st2
        else:
            adb.keyevent(KEY_DPAD_DOWN, settle=0.4)
        if time.monotonic() >= deadline:
            break
    return diag.get_state(timeout=5.0)


def _save_shot(adb, out_dir, filename, save_screenshots):
    png = adb.screencap_png(timeout=25.0)
    stats = analyze_png(png)
    path = None
    if save_screenshots:
        target = Path(out_dir) / filename
        target.write_bytes(png)
        path = str(target)
    return stats, path


def run_smoke_case(emu, out_dir, save_screenshots):
    """Boot smoke check: verify 1920x1080 wm size, D-pad responsiveness and non-blank screencap."""
    checks = []
    errors = []

    def record(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            errors.append(f"{name}: {detail}" if detail else name)

    wm_out = emu.adb.shell("wm", "size", timeout=10.0, check=False).stdout
    dims = parse_wm_size(wm_out)
    record("wm_size_1080p", dims == (TV_WIDTH, TV_HEIGHT), f"dims={dims!r} raw={wm_out.strip()!r}")

    emu.adb.keyevent(KEY_HOME, settle=2.0)
    emu.adb.keyevent(KEY_DPAD_RIGHT, settle=0.6)
    emu.adb.keyevent(KEY_DPAD_LEFT, settle=0.6)

    stats, shot_path = _save_shot(emu.adb, out_dir, "smoke_tv_home.png", save_screenshots)
    record(
        "screencap_non_blank_1080p",
        stats["non_blank"] and stats["width"] == TV_WIDTH and stats["height"] == TV_HEIGHT,
        f"{stats['width']}x{stats['height']} distinct={stats['distinct_colors']} std={stats['luma_std']}",
    )
    return {
        "mode": "smoke",
        "ok": not errors and all(c["ok"] for c in checks),
        "accel_mode": emu.accel_mode,
        "boot_elapsed_sec": emu.boot_elapsed_sec,
        "wm_size": list(dims) if dims else None,
        "pixel_stats": stats,
        "screenshot": shot_path,
        "checks": checks,
        "errors": errors,
    }


def run_release_case(emu, apk_path, diag_port, out_dir, save_screenshots):
    """Install Release APK and assert Leanback entry, non-blank frame, strict release gating and zero crashes."""
    started = time.monotonic()
    checks = []
    errors = []

    def record(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            errors.append(f"{name}: {detail}" if detail else name)

    emu.adb.shell("logcat", "-c", timeout=10.0, check=False)
    emu.adb.run("uninstall", APP_ID, timeout=30.0, check=False)
    install_res = emu.adb.run("install", "-r", str(apk_path), timeout=120.0, check=False)
    record("release_install", install_res.returncode == 0, redact_text((install_res.stdout + " " + install_res.stderr).strip()[:160]))
    if install_res.returncode != 0:
        return {"mode": "release", "ok": False, "checks": checks, "errors": errors}

    leanback_res = emu.adb.shell(
        "cmd", "package", "resolve-activity", "--brief",
        "-c", "android.intent.category.LEANBACK_LAUNCHER", APP_ID,
        timeout=15.0, check=False,
    )
    leanback_ok = leanback_res.returncode == 0 and APP_ID in leanback_res.stdout
    record("leanback_launcher_resolved", leanback_ok, leanback_res.stdout.strip().replace("\n", " | ")[:160])

    # Capture TV home launcher screen before starting app.
    emu.adb.keyevent(KEY_HOME, settle=1.5)
    home_stats, home_shot = _save_shot(emu.adb, out_dir, "00_tv_home.png", save_screenshots)

    # Intentionally pass --ez xc_debug true to verify release builds ignore it.
    launch_res = emu.adb.shell(
        "am", "start", "-W", "-n", MAIN_ACTIVITY, "--ez", "xc_debug", "true",
        timeout=30.0, check=False,
    )
    record("release_launch", launch_res.returncode == 0 and "Error" not in launch_res.stdout,
           redact_text(launch_res.stdout.strip().replace("\n", " | ")[:160]))

    time.sleep(3.5)
    pid_res = emu.adb.shell("pidof", APP_ID, timeout=10.0, check=False)
    pid_text = pid_res.stdout.strip()
    record("release_process_alive", pid_res.returncode == 0 and bool(pid_text), f"pid={pid_text!r}")

    run_as_ok, run_as_detail = emu.adb.verify_run_as_rejected(APP_ID)
    record("release_run_as_rejected", run_as_ok, run_as_detail)

    emu.adb.forward_tcp(diag_port, diag_port)
    try:
        diag = DiagnosticsClient("127.0.0.1", diag_port, timeout=2.0)
        refused = diag.probe_refused(timeout=1.5)
        record("release_diag_port_refused", refused, f"port={diag_port} refused={refused}")
    finally:
        emu.adb.remove_forward_tcp(diag_port)

    # Wait past the OLED BootIntro fade so the steady post-boot screen is captured cleanly.
    stats, shot_path = None, None
    shot_deadline = time.monotonic() + 12.0
    sent_skip = False
    while True:
        stats, shot_path = _save_shot(emu.adb, out_dir, "release_1080p.png", save_screenshots)
        if stats["non_blank"] and stats["width"] == TV_WIDTH and stats["height"] == TV_HEIGHT:
            break
        if time.monotonic() >= shot_deadline:
            break
        if not sent_skip:
            emu.adb.keyevent(KEY_DPAD_CENTER, settle=0.6)
            sent_skip = True
        time.sleep(1.5)
    record(
        "release_screenshot_non_blank_1080p",
        stats["non_blank"] and stats["width"] == TV_WIDTH and stats["height"] == TV_HEIGHT,
        f"{stats['width']}x{stats['height']} distinct={stats['distinct_colors']} std={stats['luma_std']}",
    )

    overlay_res = verify_overlay_presentation_display(emu.adb)
    record(
        "release_overlay_presentation_display_safe",
        overlay_res["ok"],
        f"overlay_seen={overlay_res['overlay_seen']} alive_during={overlay_res['alive_during']} alive_after={overlay_res['alive_after']}",
    )

    logcat_out = emu.adb.shell("logcat", "-d", "-v", "brief", timeout=20.0, check=False).stdout
    crashes = detect_logcat_crashes(logcat_out)
    record("release_zero_crashes", not crashes, f"count={len(crashes)}" + (f" first={crashes[0]}" if crashes else ""))

    emu.adb.shell("am", "force-stop", APP_ID, timeout=10.0, check=False)
    return {
        "mode": "release",
        "ok": not errors and all(c["ok"] for c in checks),
        "elapsed_sec": round(time.monotonic() - started, 3),
        "pixel_stats": stats,
        "screenshot": shot_path,
        "tv_home_pixel_stats": home_stats,
        "tv_home_screenshot": home_shot,
        "crashes": crashes,
        "checks": checks,
        "errors": errors,
    }


def run_debug_tour_case(emu, apk_path, diag_port, out_dir, save_screenshots, seed_entries=None, tour=False, timeout=180.0):
    """Install Debug APK, optionally seed conf via run-as, verify DiagnosticsLocal and capture 7-screen tour."""
    started = time.monotonic()
    deadline = started + timeout
    checks = []
    errors = []
    tour_screens = {}

    def record(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            errors.append(f"{name}: {detail}" if detail else name)

    emu.adb.shell("logcat", "-c", timeout=10.0, check=False)
    emu.adb.run("uninstall", APP_ID, timeout=30.0, check=False)
    install_res = emu.adb.run("install", "-r", str(apk_path), timeout=120.0, check=False)
    record("debug_install", install_res.returncode == 0, redact_text((install_res.stdout + " " + install_res.stderr).strip()[:160]))
    if install_res.returncode != 0:
        return {"mode": "debug", "ok": False, "checks": checks, "errors": errors}

    emu.adb.forward_tcp(diag_port, diag_port)
    diag = DiagnosticsClient("127.0.0.1", diag_port, timeout=5.0)
    try:
        # First launch unauthenticated so 01_boot_or_signin.png captures a clean Sign-In state.
        emu.adb.shell("am", "start", "-W", "-n", MAIN_ACTIVITY, "--ez", "xc_debug", "true",
                      timeout=30.0, check=False)
        boot_state = None
        boot_deadline = min(deadline, time.monotonic() + 30.0)
        while time.monotonic() < boot_deadline:
            try:
                st = diag.get_state(timeout=3.0)
                if st.get("screen"):
                    boot_state = st
                    break
            except (OSError, ConnectionError, ValueError, RuntimeError):
                time.sleep(0.5)
        record("debug_diag_ready", boot_state is not None,
               f"screen={boot_state.get('screen') if isinstance(boot_state, dict) else None}")

        if save_screenshots or tour:
            time.sleep(1.5)
            s_stats, s_path = _save_shot(emu.adb, out_dir, "01_boot_or_signin.png", save_screenshots)
            tour_screens["boot_or_signin"] = {
                "state": sanitize_state_for_summary(boot_state),
                "pixel_stats": s_stats,
                "screenshot": s_path,
            }
            record("debug_signin_non_blank", s_stats["non_blank"],
                   f"{s_stats['width']}x{s_stats['height']} distinct={s_stats['distinct_colors']}")

        if seed_entries:
            emu.adb.shell("am", "force-stop", APP_ID, timeout=10.0, check=False)
            seeded_count = emu.adb.seed_conf(APP_ID, seed_entries)
            record("debug_seed_conf", seeded_count == len(seed_entries), f"files={seeded_count}")
            emu.adb.shell("am", "start", "-W", "-n", MAIN_ACTIVITY, "--ez", "xc_debug", "true",
                          timeout=30.0, check=False)

        if tour and boot_state is not None:
            home_state = {}
            home_deadline = min(deadline, time.monotonic() + max(25.0, timeout * 0.45))
            while time.monotonic() < home_deadline:
                try:
                    cur = diag.get_state(timeout=4.0)
                except (OSError, ConnectionError, ValueError, RuntimeError):
                    time.sleep(0.5)
                    continue
                if cur.get("screen") == "home" and not cur.get("loading"):
                    home_state = cur
                    if _count_actions_by_kind(cur, "title") > 0 or _count_actions_by_kind(cur, "console") > 0:
                        break
                elif cur.get("screen") == "home":
                    home_state = cur
                time.sleep(0.6)
            time.sleep(2.5)
            try:
                home_state = diag.get_state(timeout=4.0)
            except (OSError, ConnectionError, ValueError, RuntimeError):
                pass
            h_stats, h_path = _save_shot(emu.adb, out_dir, "02_home.png", save_screenshots)
            tour_screens["home"] = {
                "state": sanitize_state_for_summary(home_state),
                "pixel_stats": h_stats,
                "screenshot": h_path,
            }
            record("tour_home_non_blank", h_stats["non_blank"],
                   f"screen={home_state.get('screen')} titles={_count_actions_by_kind(home_state, 'title')}")

            lib_state = _navigate_header_and_open(emu.adb, diag, "nav:library", "library", deadline)
            time.sleep(2.0)
            lib_state = diag.get_state(timeout=4.0)
            l_stats, l_path = _save_shot(emu.adb, out_dir, "03_library.png", save_screenshots)
            tour_screens["library"] = {
                "state": sanitize_state_for_summary(lib_state),
                "pixel_stats": l_stats,
                "screenshot": l_path,
            }
            record("tour_library_screen", lib_state.get("screen") == "library",
                   f"screen={lib_state.get('screen')}")

            con_state = _open_screen_via_guide(emu.adb, diag, "guide:consoles", "consoles", deadline)
            time.sleep(1.5)
            con_state = diag.get_state(timeout=4.0)
            c_stats, c_path = _save_shot(emu.adb, out_dir, "04_consoles.png", save_screenshots)
            tour_screens["consoles"] = {
                "state": sanitize_state_for_summary(con_state),
                "pixel_stats": c_stats,
                "screenshot": c_path,
            }
            record("tour_consoles_screen", con_state.get("screen") == "consoles",
                   f"screen={con_state.get('screen')}")

            # Navigate back to Home/Library to open a Game Detail screen.
            _navigate_header_and_open(emu.adb, diag, "nav:home", "home", deadline)
            detail_state = _open_game_detail(emu.adb, diag, deadline)
            time.sleep(1.5)
            detail_state = diag.get_state(timeout=4.0)
            d_stats, d_path = _save_shot(emu.adb, out_dir, "05_game_detail.png", save_screenshots)
            tour_screens["game_detail"] = {
                "state": sanitize_state_for_summary(detail_state),
                "pixel_stats": d_stats,
                "screenshot": d_path,
            }
            record("tour_game_detail_non_blank", d_stats["non_blank"],
                   f"screen={detail_state.get('screen')}")

            guide_state = _open_guide(emu.adb, diag, deadline)
            time.sleep(1.0)
            guide_state = diag.get_state(timeout=4.0)
            g_stats, g_path = _save_shot(emu.adb, out_dir, "06_guide.png", save_screenshots)
            tour_screens["guide"] = {
                "state": sanitize_state_for_summary(guide_state),
                "pixel_stats": g_stats,
                "screenshot": g_path,
            }
            record("tour_guide_modal", guide_state.get("modal") == "guide",
                   f"modal={guide_state.get('modal')}")

            set_state = _open_screen_via_guide(emu.adb, diag, "guide:settings", "settings", deadline)
            time.sleep(1.0)
            set_state = diag.get_state(timeout=4.0)
            st_stats, st_path = _save_shot(emu.adb, out_dir, "07_settings.png", save_screenshots)
            tour_screens["settings"] = {
                "state": sanitize_state_for_summary(set_state),
                "pixel_stats": st_stats,
                "screenshot": st_path,
            }
            record("tour_settings_screen", set_state.get("screen") == "settings",
                   f"screen={set_state.get('screen')}")
    finally:
        emu.adb.remove_forward_tcp(diag_port)

    logcat_out = emu.adb.shell("logcat", "-d", "-v", "brief", timeout=20.0, check=False).stdout
    crashes = detect_logcat_crashes(logcat_out)
    record("debug_zero_crashes", not crashes, f"count={len(crashes)}" + (f" first={crashes[0]}" if crashes else ""))

    emu.adb.shell("am", "force-stop", APP_ID, timeout=10.0, check=False)
    return {
        "mode": "debug",
        "ok": not errors and all(c["ok"] for c in checks),
        "elapsed_sec": round(time.monotonic() - started, 3),
        "seeded": bool(seed_entries),
        "tour": tour_screens if tour else None,
        "crashes": crashes,
        "checks": checks,
        "errors": errors,
    }


def build_parser():
    parser = argparse.ArgumentParser(
        description="Containerized KVM-accelerated Android TV Emulator E2E runner for OpenXCloud"
    )
    parser.add_argument("--apk", help="Path to Release APK (default: newest dist/OpenXCloud_*_android.apk)")
    parser.add_argument("--debug-apk", help="Path to Debug APK (default: newest dist/OpenXCloud_*_android-debug.apk)")
    parser.add_argument("--seed-conf", help="Debug-only directory with conf files (tokens.json, settings.json, cache/*)")
    parser.add_argument("--tour", action="store_true", help="Capture 7-screen Android TV debug tour")
    shot_group = parser.add_mutually_exclusive_group()
    shot_group.add_argument("--screenshots", action="store_true", help="Save 1920x1080 PNG screenshots under --out")
    shot_group.add_argument("--assert-only", "--no-screenshots", dest="assert_only", action="store_true",
                            help="Run assertions without saving PNG screenshot files")
    parser.add_argument("--validate", action="store_true", help="Validate APK(s) statically and exit")
    parser.add_argument("--dry-run", action="store_true", help="Validate and print execution plan without emulator")
    parser.add_argument("--smoke-only", action="store_true", help="Boot emulator and verify 1920x1080 screencap without APKs")
    parser.add_argument("--out", help="Output directory (default: .local/e2e-android/<timestamp>)")
    parser.add_argument("--timeout", type=float, default=180.0, help="Per-case / boot timeout in seconds (default: 180)")
    parser.add_argument(
        "--profile",
        choices=("tv", "automotive"),
        default="tv",
        help="Target emulator/validation profile: tv (default) or automotive (AAOS parked-app checks)",
    )
    parser.add_argument(
        "--avd",
        default=None,
        help="AVD name (default: ANDROID_TV_AVD/openxcloud_tv for tv, ANDROID_AUTO_AVD/openxcloud_automotive for automotive)",
    )
    parser.add_argument("--port", type=int, default=5554, help="Emulator console port (default: 5554)")
    parser.add_argument("--diag-port", type=int, default=DIAG_PORT_DEFAULT, help="DiagnosticsLocal TCP port (default: 19847)")
    parser.add_argument("--gpu", default=os.environ.get("ANDROID_TV_GPU", "swiftshader_indirect"), help="Emulator GPU mode")
    parser.add_argument("--memory", type=int, default=2048, help="Emulator RAM in MB (default: 2048)")
    parser.add_argument("--aapt2", help="Explicit aapt2 path")
    parser.add_argument("--adb", help="Explicit adb path")
    parser.add_argument("--emulator", help="Explicit emulator path")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.avd is None:
        args.avd = (
            os.environ.get("ANDROID_AUTO_AVD", "openxcloud_automotive")
            if args.profile == "automotive"
            else os.environ.get("ANDROID_TV_AVD", "openxcloud_tv")
        )
    if args.timeout <= 0:
        print("e2e_android: --timeout must be positive", file=sys.stderr)
        return 2

    seed_entries = None
    if args.seed_conf:
        try:
            seed_entries = load_seed_conf(args.seed_conf)
        except (OSError, ValueError) as exc:
            print(f"e2e_android: invalid --seed-conf: {exc}", file=sys.stderr)
            return 2

    repo_root = Path(__file__).resolve().parents[2]
    save_screenshots = bool(args.screenshots) and not bool(args.assert_only)
    timestamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    out_dir = Path(args.out) if args.out else (repo_root / ".local" / "e2e-android" / timestamp)

    if args.smoke_only:
        if args.dry_run:
            plan = {
                "smoke_only": True,
                "profile": args.profile,
                "avd": args.avd,
                "port": args.port,
                "gpu": args.gpu,
                "memory": args.memory,
                "save_screenshots": save_screenshots,
                "timeout": args.timeout,
                "out_dir": str(out_dir),
            }
            print(json.dumps(plan, indent=2, sort_keys=True))
            return 0
        out_dir.mkdir(parents=True, exist_ok=True)
        adb_bin = find_adb(args.adb)
        emu_bin = find_emulator(args.emulator)
        with EmulatorSession(adb_bin, emu_bin, args.avd, port=args.port, gpu=args.gpu,
                             memory=args.memory, boot_timeout=args.timeout) as emu:
            result = run_smoke_case(emu, out_dir, save_screenshots)
        summary = {"ok": result["ok"], "out_dir": str(out_dir), "runs": [result]}
        (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"Android TV smoke result: {'PASS' if result['ok'] else 'FAIL'} "
              f"(boot={result['boot_elapsed_sec']}s wm_size={result['wm_size']})")
        return 0 if result["ok"] else 1

    release_apk = Path(args.apk) if args.apk else find_default_apk(repo_root / "dist", debug=False)
    debug_apk = Path(args.debug_apk) if args.debug_apk else find_default_apk(repo_root / "dist", debug=True)
    if release_apk is None and debug_apk is None:
        print(
            f"e2e_android: no Android APK found under {repo_root / 'dist'}; pass --apk and/or --debug-apk",
            file=sys.stderr,
        )
        return 1

    aapt2_bin = find_aapt2(args.aapt2)
    release_meta = None
    debug_meta = None
    try:
        if release_apk is not None:
            release_meta = validate_apk(
                release_apk, expect_debuggable=False, aapt2_bin=aapt2_bin, profile=args.profile
            )
        if debug_apk is not None:
            debug_meta = validate_apk(
                debug_apk, expect_debuggable=True, aapt2_bin=aapt2_bin, profile=args.profile
            )
    except (OSError, ValueError) as exc:
        print(f"e2e_android: invalid APK: {exc}", file=sys.stderr)
        return 2

    if args.validate:
        print(json.dumps({"release_apk": release_meta, "debug_apk": debug_meta}, indent=2, sort_keys=True))
        return 0

    if args.dry_run:
        plan = {
            "profile": args.profile,
            "release_apk": release_meta,
            "debug_apk": debug_meta,
            "avd": args.avd,
            "port": args.port,
            "diag_port": args.diag_port,
            "gpu": args.gpu,
            "memory": args.memory,
            "save_screenshots": save_screenshots,
            "seed_conf_count": len(seed_entries) if seed_entries else 0,
            "tour": bool(args.tour),
            "timeout": args.timeout,
            "out_dir": str(out_dir),
        }
        print(json.dumps(plan, indent=2, sort_keys=True))
        return 0

    out_dir.mkdir(parents=True, exist_ok=True)
    if seed_entries:
        os.chmod(out_dir, 0o700)
    adb_bin = find_adb(args.adb)
    emu_bin = find_emulator(args.emulator)
    run_started = time.monotonic()
    runs = []
    prev_sigterm = signal.getsignal(signal.SIGTERM)

    def _handle_sigterm(signum, frame):
        raise SystemExit(143)

    signal.signal(signal.SIGTERM, _handle_sigterm)
    try:
        with EmulatorSession(adb_bin, emu_bin, args.avd, port=args.port, gpu=args.gpu,
                             memory=args.memory, boot_timeout=args.timeout) as emu:
            wm_out = emu.adb.shell("wm", "size", timeout=10.0, check=False).stdout
            dims = parse_wm_size(wm_out)
            if dims != (TV_WIDTH, TV_HEIGHT):
                print(f"e2e_android: warning: expected {TV_WIDTH}x{TV_HEIGHT}, got {dims!r}", file=sys.stderr)
            if release_apk is not None:
                print("== android-tv (release)", flush=True)
                res = run_release_case(emu, release_apk, args.diag_port, out_dir, save_screenshots)
                runs.append(res)
                print(f"   {'PASS' if res['ok'] else 'FAIL'}", flush=True)
                for c in res["checks"]:
                    if not c["ok"]:
                        print(f"   - FAIL {c['name']}: {c['detail']}", flush=True)
            if debug_apk is not None:
                print("== android-tv (debug)", flush=True)
                res = run_debug_tour_case(
                    emu, debug_apk, args.diag_port, out_dir, save_screenshots,
                    seed_entries=seed_entries, tour=bool(args.tour), timeout=args.timeout,
                )
                runs.append(res)
                print(f"   {'PASS' if res['ok'] else 'FAIL'}", flush=True)
                for c in res["checks"]:
                    if not c["ok"]:
                        print(f"   - FAIL {c['name']}: {c['detail']}", flush=True)
    finally:
        signal.signal(signal.SIGTERM, prev_sigterm)

    overall_ok = bool(runs) and all(r["ok"] for r in runs)
    summary = {
        "ok": overall_ok,
        "profile": args.profile,
        "elapsed_sec": round(time.monotonic() - run_started, 3),
        "release_apk": release_meta,
        "debug_apk": debug_meta,
        "avd": args.avd,
        "save_screenshots": save_screenshots,
        "tour": bool(args.tour),
        "seeded": bool(seed_entries),
        "out_dir": str(out_dir),
        "runs": runs,
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(f"artifacts: {out_dir}")
    print(f"Android TV E2E result: {'PASS' if overall_ok else 'FAIL'} ({len(runs)} run(s), {summary['elapsed_sec']:.2f}s)")
    return 0 if overall_ok else 1


if __name__ == "__main__":
    sys.exit(main())
