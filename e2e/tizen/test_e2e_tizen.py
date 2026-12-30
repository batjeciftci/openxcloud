#!/usr/bin/env python3
"""Host-side unit tests for the containerized Tizen WASM E2E harness and workbench."""
import json
import os
import shutil
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
HARNESS = HERE / "e2e-tizen.sh"
RUNNER = HERE / "e2e_tizen.py"
CONTAINERS = REPO / "ci" / "scripts" / "containers.sh"

sys.path.insert(0, str(HERE))
import e2e_tizen  # noqa: E402

SAMPLE_CONFIG_XML = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<widget xmlns="http://www.w3.org/ns/widgets" xmlns:tizen="http://tizen.org/ns/widgets"'
    ' id="http://github.com/batjeciftci/openxcloud" version="0.4.2" viewmodes="maximized">\n'
    '  <tizen:application id="OpenXCloud.OpenXCloud" package="OpenXCloud" required_version="5.5"/>\n'
    '  <content src="index.html"/>\n'
    '  <name>OpenXCloud</name>\n'
    '</widget>\n'
)


def make_wgt(path, members=None, extra=None, symlink_entry=None):
    payloads = {
        "config.xml": SAMPLE_CONFIG_XML.encode("utf-8"),
        "index.html": b"<!DOCTYPE html><html><body><canvas id='canvas'></canvas></body></html>",
        "platform.js": b"// platform shim test\n",
        "xcloud-tizen.wasm": b"\x00asm\x01\x00\x00\x00",
        "xcloud-tizen.js": b"var Module = {};\n",
        "xcloud-tizen.data": b"PKG\x00",
        "xcloud-tizen.worker.js": b"// worker\n",
        "author-signature.xml": b"<Signature/>",
        "signature1.xml": b"<Signature/>",
    }
    if members is not None:
        payloads = members
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data in payloads.items():
            zf.writestr(name, data)
        for name, data in (extra or []):
            zf.writestr(name, data)
        if symlink_entry is not None:
            name, target = symlink_entry
            info = zipfile.ZipInfo(name)
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            zf.writestr(info, target.encode("utf-8"))


def make_png(width, height, color_fn, color_type=6, filter_type=0):
    def chunk(ctype, data):
        body = ctype + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    raw = bytearray()
    for y in range(height):
        raw.append(filter_type)
        row = bytearray()
        for x in range(width):
            rgba = color_fn(x, y)
            if color_type == 6:
                row.extend(rgba)
            elif color_type == 2:
                row.extend(rgba[:3])
            else:
                raise ValueError(f"unsupported test color_type: {color_type}")
        if filter_type == 1:
            bpp = 4 if color_type == 6 else 3
            encoded = bytearray(row)
            for i in range(bpp, len(row)):
                encoded[i] = (row[i] - row[i - bpp]) & 0xFF
            raw.extend(encoded)
        else:
            raw.extend(row)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw)))
        + chunk(b"IEND", b"")
    )


def main():
    checks = 0

    def check(cond, msg):
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError(msg)

    tmpdir = Path(tempfile.mkdtemp(prefix="xc-e2e-tizen-test-"))
    try:
        # 1. WGT validation and safe extraction.
        valid_wgt = tmpdir / "OpenXCloud_0.4.2_tizen.wgt"
        make_wgt(valid_wgt)
        meta = e2e_tizen.validate_wgt(valid_wgt)
        check(meta["config"]["version"] == "0.4.2", f"unexpected version: {meta}")
        check(meta["config"]["package_id"] == "OpenXCloud", f"unexpected package_id: {meta}")
        check(meta["config"]["app_id"] == "OpenXCloud.OpenXCloud", f"unexpected app_id: {meta}")
        check(meta["member_count"] == len(e2e_tizen.REQUIRED_WGT_MEMBERS), f"unexpected member count: {meta}")

        extract_dir = tmpdir / "unpacked"
        e2e_tizen.extract_wgt(valid_wgt, extract_dir)
        for member in e2e_tizen.REQUIRED_WGT_MEMBERS:
            check((extract_dir / member).is_file(), f"missing extracted member: {member}")

        # Missing required member must be rejected.
        missing_wgt = tmpdir / "missing.wgt"
        partial = {
            "config.xml": SAMPLE_CONFIG_XML.encode("utf-8"),
            "index.html": b"<html></html>",
        }
        make_wgt(missing_wgt, members=partial)
        try:
            e2e_tizen.validate_wgt(missing_wgt)
            check(False, "expected ValueError for missing required WGT members")
        except ValueError as exc:
            check("missing required WGT member" in str(exc), f"unexpected missing error: {exc}")

        # Traversal, absolute, backslash, drive-letter, symlink, and special file entries must be rejected.
        for label, extra, special_entry in (
            ("dotdot", [("../escape.txt", b"bad")], None),
            ("absolute", [("/etc/passwd", b"bad")], None),
            ("backslash", [("foo\\..\\bar", b"bad")], None),
            ("drive", [("C:/evil.txt", b"bad")], None),
            ("symlink", None, ("link.js", stat.S_IFLNK | 0o777, b"/etc/passwd")),
            ("fifo", None, ("pipe.fifo", stat.S_IFIFO | 0o644, b"")),
            ("sock", None, ("dev.sock", stat.S_IFSOCK | 0o644, b"")),
            ("chrdev", None, ("tty.dev", stat.S_IFCHR | 0o600, b"")),
        ):
            bad_wgt = tmpdir / f"bad-{label}.wgt"
            make_wgt(bad_wgt, extra=extra)
            if special_entry is not None:
                sname, smode, sdata = special_entry
                with zipfile.ZipFile(bad_wgt, "a", compression=zipfile.ZIP_DEFLATED) as zf:
                    info = zipfile.ZipInfo(sname)
                    info.external_attr = smode << 16
                    zf.writestr(info, sdata)
            try:
                e2e_tizen.validate_wgt(bad_wgt)
                check(False, f"expected ValueError for {label} WGT")
            except ValueError as exc:
                msg = str(exc)
                check("unsafe zip member" in msg or "symlink" in msg or "special file" in msg,
                      f"unexpected error for {label}: {msg}")

        # 2. Local HTTP server headers (COOP/COEP/CORP) and application/wasm MIME type.
        with e2e_tizen.WidgetServer(extract_dir) as server:
            with urllib.request.urlopen(f"{server.base_url}/xcloud-tizen.wasm", timeout=5) as resp:
                body = resp.read()
                check(body.startswith(b"\x00asm"), "wasm payload mismatch")
                check(resp.headers.get("Content-Type") == "application/wasm",
                      f"bad wasm Content-Type: {resp.headers.get('Content-Type')}")
                check(resp.headers.get("Cross-Origin-Opener-Policy") == "same-origin",
                      f"missing COOP: {resp.headers.get('Cross-Origin-Opener-Policy')}")
                check(resp.headers.get("Cross-Origin-Embedder-Policy") == "require-corp",
                      f"missing COEP: {resp.headers.get('Cross-Origin-Embedder-Policy')}")
                check(resp.headers.get("Cross-Origin-Resource-Policy") == "same-origin",
                      f"missing CORP: {resp.headers.get('Cross-Origin-Resource-Policy')}")
            with urllib.request.urlopen(f"{server.base_url}/xcloud-tizen.js", timeout=5) as resp:
                ctype = resp.headers.get("Content-Type", "")
                check("javascript" in ctype, f"bad js Content-Type: {ctype}")
                check(resp.headers.get("Cross-Origin-Opener-Policy") == "same-origin", "js missing COOP")
                check(resp.headers.get("Cross-Origin-Embedder-Policy") == "require-corp", "js missing COEP")

        # 3. PNG pixel analyzer distinguishes blank vs rendered images (including Sub filter).
        blank_png = make_png(32, 32, lambda x, y: (11, 17, 21, 255), color_type=6, filter_type=0)
        blank_stats = e2e_tizen.analyze_png(blank_png)
        check(blank_stats["non_blank"] is False, f"solid image should be blank: {blank_stats}")

        rendered_png = make_png(
            32, 32,
            lambda x, y: (240, 240, 240, 255) if (x < 16 and y < 16) else (11, 17, 21, 255),
            color_type=6, filter_type=1,
        )
        rendered_stats = e2e_tizen.analyze_png(rendered_png)
        check(rendered_stats["non_blank"] is True, f"two-tone image should be non-blank: {rendered_stats}")
        check(rendered_stats["distinct_colors"] >= 2, f"expected >=2 distinct colors: {rendered_stats}")

        # 4. Tizen shim mandatory-key rejection logic (executed in node when present).
        shim_js = e2e_tizen.build_tizen_shim_js("6.5")
        check("InvalidValuesError" in shim_js, "shim must throw InvalidValuesError")
        check("http://tizen.org/feature/platform.version" in shim_js, "shim missing platform.version capability")
        node = shutil.which("node")
        if node:
            probe = (
                "global.window = {};\n"
                + shim_js
                + "\n"
                "const w = global.window;\n"
                "if (w.webapis.productinfo.getVersion() !== '6.5') process.exit(11);\n"
                "if (w.tizen.systeminfo.getCapability('http://tizen.org/feature/platform.version') !== '6.5') process.exit(12);\n"
                "w.tizen.tvinputdevice.registerKeyBatch(['ColorF0Red', 'Info']);\n"
                "if (w.__xcTizenShim.registeredKeys.length !== 2) process.exit(13);\n"
                "let batchErr = '';\n"
                "try { w.tizen.tvinputdevice.registerKeyBatch(['ColorF0Red', 'Return']); }\n"
                "catch (e) { batchErr = e.name; }\n"
                "if (batchErr !== 'InvalidValuesError') process.exit(14);\n"
                "if (w.__xcTizenShim.registeredKeys.length !== 2) process.exit(15);\n"
                "let singleErr = '';\n"
                "try { w.tizen.tvinputdevice.registerKey('Exit'); }\n"
                "catch (e) { singleErr = e.name; }\n"
                "if (singleErr !== 'InvalidValuesError') process.exit(16);\n"
                "w.tizen.application.getCurrentApplication().exit();\n"
                "if (w.__xcTizenShim.exitCalls.length !== 1) process.exit(17);\n"
                "console.log('SHIM_OK');\n"
            )
            r = subprocess.run([node, "-e", probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "SHIM_OK" in r.stdout,
                  f"shim runtime check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

        # 5. CLI --validate and --dry-run (no Chromium needed).
        r = subprocess.run(["bash", "-n", str(HARNESS)], capture_output=True, text=True)
        check(r.returncode == 0, f"e2e-tizen.sh syntax: {r.stderr}")
        r = subprocess.run([str(HARNESS), "--validate", "--wgt", str(valid_wgt)],
                           cwd=str(REPO), capture_output=True, text=True, timeout=10)
        check(r.returncode == 0, f"--validate failed: {r.stdout} {r.stderr}")
        val_meta = json.loads(r.stdout)
        check(val_meta["config"]["version"] == "0.4.2", f"--validate metadata: {val_meta}")

        r = subprocess.run([str(HARNESS), "--dry-run", "--all-versions", "--screenshots", "--wgt", str(valid_wgt)],
                           cwd=str(REPO), capture_output=True, text=True, timeout=10)
        check(r.returncode == 0, f"--dry-run failed: {r.stdout} {r.stderr}")
        plan = json.loads(r.stdout)
        check(plan["versions"] == ["5.5", "6.5"], f"--dry-run versions: {plan}")
        check(plan["modes"] == ["debug", "release"], f"--dry-run modes: {plan}")
        check(plan["save_screenshots"] is True, f"--dry-run screenshots: {plan}")

        r = subprocess.run([str(HARNESS), "--validate", "--wgt", str(missing_wgt)],
                           cwd=str(REPO), capture_output=True, text=True, timeout=10)
        check(r.returncode == 2 and "missing required WGT member" in r.stderr,
              f"--validate must fail on incomplete WGT: rc={r.returncode} err={r.stderr}")

        # 6. containers.sh syntax, usage, webos alias, and stubbed tizen-* dispatch.
        r = subprocess.run(["bash", "-n", str(CONTAINERS)], capture_output=True, text=True)
        check(r.returncode == 0, f"containers.sh syntax: {r.stderr}")
        r = subprocess.run([str(CONTAINERS)], cwd=str(REPO), capture_output=True, text=True)
        check(r.returncode == 2 and "webos" in r.stderr and "tizen-build" in r.stderr
              and "tizen-e2e" in r.stderr and "tizen-install" in r.stderr,
              f"containers.sh usage mismatch: {r.stderr}")
        tv_name = subprocess.run([str(CONTAINERS), "tv", "name"], cwd=str(REPO),
                                 capture_output=True, text=True, check=True).stdout.strip()
        webos_name = subprocess.run([str(CONTAINERS), "webos", "name"], cwd=str(REPO),
                                    capture_output=True, text=True, check=True).stdout.strip()
        check(tv_name == webos_name and tv_name.startswith("xc-tv-"),
              f"webos alias mismatch: tv={tv_name!r} webos={webos_name!r}")

        fake_bin = tmpdir / "bin"
        fake_bin.mkdir()
        podman_log = tmpdir / "podman.log"
        fake_podman = fake_bin / "podman"
        fake_podman.write_text(
            f"""#!/bin/sh
printf '%s\\n' "$*" >> '{podman_log}'
case "$1" in
inspect) echo true; exit 0 ;;
image) exit 0 ;;
exec) exit 0 ;;
run) exit 0 ;;
*) exit 0 ;;
esac
""",
            encoding="utf-8",
        )
        fake_podman.chmod(0o755)
        env = dict(os.environ)
        env["PATH"] = str(fake_bin) + os.pathsep + env.get("PATH", "")

        r = subprocess.run([str(CONTAINERS), "tizen-build", "build", "0.4.2"],
                           cwd=str(REPO), env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"tizen-build build failed: {r.stderr}")
        r = subprocess.run([str(CONTAINERS), "tizen-e2e", "run", "--", "--all-versions", "--screenshots"],
                           cwd=str(REPO), env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"tizen-e2e run failed: {r.stderr}")
        r = subprocess.run([str(CONTAINERS), "tizen-install", "192.168.1.50", str(valid_wgt)],
                           cwd=str(REPO), env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"tizen-install failed: {r.stderr}")

        calls = podman_log.read_text(encoding="utf-8")
        check("release/scripts/build-tizen.sh 0.4.2" in calls, f"tizen-build missing build-tizen.sh call: {calls}")
        check("e2e/tizen/e2e-tizen.sh --all-versions --screenshots" in calls,
              f"tizen-e2e missing e2e-tizen.sh call: {calls}")
        check("sdb connect" in calls and "tizen install" in calls and "192.168.1.50:26101" in calls,
              f"tizen-install missing sdb/tizen install call: {calls}")

        # 7. WebSocket mid-frame socket.timeout must not desync framing.
        client_sock, peer_sock = socket.socketpair()
        try:
            cdp = e2e_tizen.CdpClient("ws://127.0.0.1:9999/devtools/page/1", timeout=1.0)
            cdp.sock = client_sock
            payload1 = b"x" * 200  # triggers 16-bit extended length header (126)
            frame1 = bytes([0x81, 126]) + struct.pack("!H", len(payload1)) + payload1
            # Split inside the extended length header, timeout, then send payload prefix, timeout, then finish.
            peer_sock.sendall(frame1[:3])
            try:
                cdp._read_message(0.05)
                check(False, "expected socket.timeout on partial WS header")
            except socket.timeout:
                pass
            peer_sock.sendall(frame1[3:50])
            try:
                cdp._read_message(0.05)
                check(False, "expected socket.timeout on partial WS payload")
            except socket.timeout:
                pass
            peer_sock.sendall(frame1[50:])
            op1, got1 = cdp._read_message(0.5)
            check(op1 == 0x1 and got1 == payload1,
                  f"mid-frame timeout corrupted message: op={op1} len={len(got1)}")
            # Next frame must parse cleanly with no leftover bytes.
            payload2 = b'{"ok":true}'
            frame2 = bytes([0x81, len(payload2)]) + payload2
            peer_sock.sendall(frame2)
            op2, got2 = cdp._read_message(0.5)
            check(op2 == 0x1 and got2 == payload2,
                  f"subsequent WS frame desynced: op={op2} got={got2!r}")
        finally:
            client_sock.close()
            peer_sock.close()

        # 8. SIGTERM unwinds cleanly: kills fake Chromium child and removes temp dirs.
        sig_tmp = tmpdir / "sigterm-tmp"
        sig_tmp.mkdir()
        pid_file = tmpdir / "fake-chromium.pid"
        fake_chromium = tmpdir / "fake-chromium"
        fake_chromium.write_text(
            f"#!/bin/sh\necho $$ > '{pid_file}'\nexec sleep 30\n",
            encoding="utf-8",
        )
        fake_chromium.chmod(0o755)
        sig_env = dict(os.environ)
        sig_env["TMPDIR"] = str(sig_tmp)
        sig_out = tmpdir / "sigterm-out"
        proc = subprocess.Popen(
            [
                sys.executable, str(RUNNER),
                "--wgt", str(valid_wgt),
                "--chromium", str(fake_chromium),
                "--out", str(sig_out),
                "--timeout", "30",
            ],
            cwd=str(REPO),
            env=sig_env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline and not pid_file.exists():
                if proc.poll() is not None:
                    break
                time.sleep(0.05)
            check(pid_file.is_file(), "fake chromium never started during SIGTERM test")
            child_pid = int(pid_file.read_text(encoding="utf-8").strip())
            proc.send_signal(signal.SIGTERM)
            rc = proc.wait(timeout=5.0)
            check(rc == 143, f"expected exit code 143 on SIGTERM, got {rc}")
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and Path(f"/proc/{child_pid}").exists():
                time.sleep(0.05)
            check(not Path(f"/proc/{child_pid}").exists(),
                  f"SIGTERM leaked Chromium child pid {child_pid}")
            leftovers = [p.name for p in sig_tmp.iterdir()
                         if p.name.startswith("xc-tizen-wgt-") or p.name.startswith("xc-tizen-prof-")]
            check(not leftovers, f"SIGTERM leaked temp dirs: {leftovers}")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=3)

        # 9. Proxy domain allowlist and SSRF rejection.
        def fake_public_dns(host, port, type=0):
            return [(socket.AF_INET, socket.SOCK_STREAM, 6, "", ("20.33.128.1", port))]

        def fake_loopback_dns(host, port, type=0):
            return [(socket.AF_INET, socket.SOCK_STREAM, 6, "", ("127.0.0.1", port))]

        def fake_metadata_dns(host, port, type=0):
            return [(socket.AF_INET, socket.SOCK_STREAM, 6, "", ("169.254.169.254", port))]

        allowed_urls = [
            "https://login.microsoftonline.com/consumers/oauth2/v2.0/token",
            "https://login.live.com/oauth20_token.srf",
            "https://user.auth.xboxlive.com/user/authenticate",
            "https://xsts.auth.xboxlive.com/xsts/authorize",
            "https://profile.xboxlive.com/users/me/profile/settings",
            "https://titlehub.xboxlive.com/users/xuid(2535)/titles/titlehistory/decoration/achievement",
            "https://peoplehub.xboxlive.com/users/xuid(2535)/people/social/decoration/presenceDetail",
            "https://userstats.xboxlive.com/batch",
            "https://www.xbox.com/",
            "https://displaycatalog.mp.microsoft.com/v7.0/products",
            "https://uks.core.gssv-play-prod.xboxlive.com/v2/sessions/cloud/play",
            "https://foo.xboxservices.com/api",
            "https://aadcdn.msftauth.net/app.js",
            "https://edge.akamaized.net/img.jpg",
            "https://store-images.s-microsoft.com/image/apps.jpg",
            "https://images-eds-ssl.xboxlive.com/image",
            "https://github.com/batjeciftci/openxcloud",
            "https://raw.githubusercontent.com/batjeciftci/openxcloud/main/VERSION",
            "https://objects.githubusercontent.com/github-production-release-asset",
            "https://release-assets.githubusercontent.com/github-production-release-asset",
        ]
        for url in allowed_urls:
            parsed, host, port, addrs = e2e_tizen.validate_proxy_url(url, resolve_fn=fake_public_dns)
            check(port == 443 and addrs == ["20.33.128.1"], f"expected allowed URL {url}: {host} {port} {addrs}")
        for host in ("titlehub.xboxlive.com", "peoplehub.xboxlive.com", "userstats.xboxlive.com"):
            check(e2e_tizen.is_allowed_proxy_host(host), f"expected allowed proxy host {host}")

        blocked_cases = [
            ("http://login.microsoftonline.com/", fake_public_dns),
            ("https://127.0.0.1/secret", fake_public_dns),
            ("https://169.254.169.254/latest/meta-data/", fake_public_dns),
            ("https://10.0.0.1/internal", fake_public_dns),
            ("https://192.168.1.1/router", fake_public_dns),
            ("https://[::1]/secret", fake_public_dns),
            ("https://localhost/admin", fake_public_dns),
            ("https://evil.example.com/steal", fake_public_dns),
            ("https://notxboxlive.com/steal", fake_public_dns),
            ("https://login.microsoftonline.com.evil.com/", fake_public_dns),
            ("https://login.microsoftonline.com:8443/", fake_public_dns),
            ("https://user@login.microsoftonline.com/", fake_public_dns),
            ("https://login.microsoftonline.com/", fake_loopback_dns),
            ("https://login.microsoftonline.com/", fake_metadata_dns),
        ]
        for url, resolver in blocked_cases:
            try:
                e2e_tizen.validate_proxy_url(url, resolve_fn=resolver)
                check(False, f"expected SSRF/allowlist block for {url}")
            except ValueError:
                pass

        # Live proxy disabled by default on WidgetServer.
        with e2e_tizen.WidgetServer(extract_dir, live_auth=False) as server:
            req = urllib.request.Request(
                f"{server.base_url}/__xc_proxy",
                data=b'{"method":"GET","url":"https://github.com/"}',
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            try:
                urllib.request.urlopen(req, timeout=5)
                check(False, "expected 404 when live_auth=False")
            except urllib.error.HTTPError as exc:
                check(exc.code == 404, f"expected 404 on disabled proxy, got {exc.code}")

        # Live proxy rejects blocked host with 403 and preserves CORP header.
        with e2e_tizen.WidgetServer(extract_dir, live_auth=True) as server:
            req = urllib.request.Request(
                f"{server.base_url}/__xc_proxy",
                data=b'{"method":"GET","url":"http://169.254.169.254/latest/meta-data/"}',
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            try:
                urllib.request.urlopen(req, timeout=5)
                check(False, "expected 403 for SSRF target on live proxy")
            except urllib.error.HTTPError as exc:
                check(exc.code == 403, f"expected 403 on SSRF target, got {exc.code}")
                check(exc.headers.get("Cross-Origin-Resource-Policy") == "same-origin",
                      "proxy error response missing CORP header")

        # Redirect-SSRF rejection: allowed host redirecting to metadata or unknown host must fail.
        orig_conn_cls = e2e_tizen._PinnedHTTPSConnection
        try:
            def make_redirect_conn(target_location):
                class _FakeResp:
                    status = 302

                    def getheader(self, name):
                        return target_location if name.lower() == "location" else None

                    def read(self, n=-1):
                        return b""

                class _FakeConn:
                    def __init__(self, target_host, target_ip, port=443, timeout=30.0, context=None):
                        pass

                    def request(self, method, path, body=None, headers=None):
                        pass

                    def getresponse(self):
                        return _FakeResp()

                    def close(self):
                        pass

                return _FakeConn

            for bad_redir in (
                "http://169.254.169.254/latest/meta-data/",
                "https://127.0.0.1/secret",
                "https://evil.example.com/steal",
            ):
                e2e_tizen._PinnedHTTPSConnection = make_redirect_conn(bad_redir)
                try:
                    e2e_tizen.forward_proxy_request(
                        "GET",
                        "https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json",
                        {},
                        b"",
                        resolve_fn=fake_public_dns,
                    )
                    check(False, f"expected redirect SSRF block for {bad_redir}")
                except ValueError:
                    pass
        finally:
            e2e_tizen._PinnedHTTPSConnection = orig_conn_cls

        # Bounded streaming gzip/deflate decompression accepts 6 MiB catalogs and rejects payloads past 16 MiB.
        check(e2e_tizen.MAX_HTTP_RESPONSE_BYTES == 16 * 1024 * 1024,
              f"expected 16 MiB cap, got {e2e_tizen.MAX_HTTP_RESPONSE_BYTES}")
        mid_raw = b"B" * (6 * 1024 * 1024)
        mid_gz = zlib.compressobj(6, zlib.DEFLATED, 16 + zlib.MAX_WBITS)
        mid_bytes = mid_gz.compress(mid_raw) + mid_gz.flush()
        check(len(e2e_tizen._decode_content_encoding(mid_bytes, "gzip")) == len(mid_raw),
              "6 MiB gzip payload should decode cleanly under 16 MiB cap")

        bomb_raw = b"A" * (e2e_tizen.MAX_HTTP_RESPONSE_BYTES + 1024)
        bomb_gz = zlib.compressobj(9, zlib.DEFLATED, 16 + zlib.MAX_WBITS)
        bomb_bytes = bomb_gz.compress(bomb_raw) + bomb_gz.flush()
        try:
            e2e_tizen._decode_content_encoding(bomb_bytes, "gzip")
            check(False, "expected ValueError for gzip expanding past 16 MiB")
        except ValueError as exc:
            check("16 MiB" in str(exc), f"unexpected gzip cap error: {exc}")

        ok_gz = zlib.compressobj(6, zlib.DEFLATED, 16 + zlib.MAX_WBITS)
        ok_bytes = ok_gz.compress(b"hello-tizen") + ok_gz.flush()
        check(e2e_tizen._decode_content_encoding(ok_bytes, "gzip") == b"hello-tizen",
              "valid gzip should decode cleanly")

        # 10. --seed-conf validation (allowlist, JSON validity, symlink rejection).
        seed_dir = tmpdir / "seed"
        (seed_dir / "cache").mkdir(parents=True)
        (seed_dir / "tokens.json").write_text('{"refresh_token":"dummy"}', encoding="utf-8")
        (seed_dir / "settings.json").write_text('{"region":"us"}', encoding="utf-8")
        (seed_dir / "cache" / "startup.json").write_text('{"version":1}', encoding="utf-8")
        (seed_dir / "cache" / "startup-avatar.bin").write_bytes(b"\x89PNG\r\n")
        (seed_dir / "ignored.txt").write_text("should not be loaded", encoding="utf-8")
        entries = e2e_tizen.load_seed_conf(seed_dir)
        entry_paths = [e["path"] for e in entries]
        check(entry_paths == [
            "tokens.json",
            "settings.json",
            "cache/startup.json",
            "cache/startup-avatar.bin",
        ], f"unexpected seed entry paths: {entry_paths}")

        bad_json_dir = tmpdir / "seed-bad-json"
        bad_json_dir.mkdir()
        (bad_json_dir / "tokens.json").write_text("{not-json", encoding="utf-8")
        try:
            e2e_tizen.load_seed_conf(bad_json_dir)
            check(False, "expected ValueError for invalid JSON in tokens.json")
        except ValueError as exc:
            check("invalid JSON" in str(exc), f"unexpected bad JSON error: {exc}")

        sym_dir = tmpdir / "seed-sym"
        sym_dir.mkdir()
        secret_file = tmpdir / "outside.json"
        secret_file.write_text('{"a":1}', encoding="utf-8")
        (sym_dir / "tokens.json").symlink_to(secret_file)
        try:
            e2e_tizen.load_seed_conf(sym_dir)
            check(False, "expected ValueError for symlinked seed file")
        except ValueError as exc:
            check("symlink" in str(exc), f"unexpected symlink error: {exc}")

        # 11. e2e-tizen.sh flag safety and --debug mode selection.
        r = subprocess.run([str(HARNESS), "--from-beanjar", "--seed-conf", str(seed_dir)],
                           cwd=str(REPO), capture_output=True, text=True, timeout=10)
        check(r.returncode == 2 and "cannot be combined" in r.stderr,
              f"--from-beanjar + --seed-conf should fail: rc={r.returncode} err={r.stderr}")
        r = subprocess.run([str(HARNESS), "--seed-conf", str(seed_dir), "--seed-conf", str(seed_dir)],
                           cwd=str(REPO), capture_output=True, text=True, timeout=10)
        check(r.returncode == 2 and "duplicate --seed-conf" in r.stderr,
              f"duplicate --seed-conf should fail: rc={r.returncode} err={r.stderr}")
        r = subprocess.run([str(HARNESS), "--dry-run", "--debug", "--tizen-version", "6.5", "--wgt", str(valid_wgt)],
                           cwd=str(REPO), capture_output=True, text=True, timeout=10)
        check(r.returncode == 0, f"--dry-run --debug failed: {r.stderr}")
        dbg_plan = json.loads(r.stdout)
        check(dbg_plan["modes"] == ["debug"], f"expected debug-only mode: {dbg_plan}")

        # 12. Release-mode gating of __xcSeedFiles and __xcHttpProxy + end-to-end local mock proxy test.
        main_cpp = (REPO / "platforms" / "tizen" / "main_tizen.cpp").read_text(encoding="utf-8")
        check("window.__xcDebugRequested !== true" in main_cpp,
              "main_tizen.cpp must strictly gate __xcSeedFiles on __xcDebugRequested === true")
        for req_name in ("tokens.json", "settings.json", "cache/startup.json", "cache/startup-avatar.bin"):
            check(f'"{req_name}"' in main_cpp, f"main_tizen.cpp allowlist missing {req_name}")
        check("FS.isLink(" in main_cpp and "FS.isFile(" in main_cpp,
              "main_tizen.cpp must reject symlink and non-regular seed targets")
        platform_js = (REPO / "platforms" / "tizen" / "app" / "platform.js").read_text(encoding="utf-8")
        if node:
            # Verify release mode fails fast with 'debug proxy disabled' and never calls fetch().
            js_probe = (
                "let fetchCalled = false;\n"
                "global.location = { search: '' };\n"
                "global.document = { getElementById: () => null };\n"
                "global.window = { __xcHttpProxy: '/__xc_proxy' };\n"
                "global.fetch = () => { fetchCalled = true; return Promise.reject(new Error('must not fetch')); };\n"
                + platform_js
                + "\n"
                "global.window.xcFetchBridge(1, 'GET', 'https://profile.xboxlive.com/test', '{}', null, 5000,\n"
                "  (status, bytes, err) => {\n"
                "    if (fetchCalled) process.exit(21);\n"
                "    if (status !== 0 || bytes !== null || err !== 'debug proxy disabled') process.exit(22);\n"
                "    console.log('FETCH_RELEASE_GATED_OK');\n"
                "  });\n"
            )
            r = subprocess.run([node, "-e", js_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "FETCH_RELEASE_GATED_OK" in r.stdout,
                  f"platform.js release gating check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            # Verify debug proxy bridge end-to-end against a real local HTTP mock server.
            import http.server
            import threading

            received = {"requests": []}

            class _MockProxyHandler(http.server.BaseHTTPRequestHandler):
                def do_POST(self):
                    n = int(self.headers.get("Content-Length", "0"))
                    payload = json.loads(self.rfile.read(n).decode("utf-8"))
                    received["requests"].append({"path": self.path, "payload": payload})
                    if payload.get("url", "").endswith("/err"):
                        body = b'{"error":"blocked-by-mock"}'
                        self.send_response(403)
                        self.send_header("Content-Type", "application/json")
                        self.send_header("Content-Length", str(len(body)))
                        self.end_headers()
                        self.wfile.write(body)
                        return
                    resp_bytes = b"\x00\x01\xfe\xffOK"
                    self.send_response(200)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("X-XC-Status", "201")
                    self.send_header("Content-Length", str(len(resp_bytes)))
                    self.end_headers()
                    self.wfile.write(resp_bytes)

                def log_message(self, fmt, *args):
                    return

            mock_srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _MockProxyHandler)
            mock_port = mock_srv.server_address[1]
            mock_thread = threading.Thread(target=mock_srv.serve_forever, daemon=True)
            mock_thread.start()
            try:
                js_e2e_probe = (
                    "global.location = { search: '?xc_debug=1' };\n"
                    "global.document = { getElementById: () => null };\n"
                    f"global.window = {{ __xcHttpProxy: 'http://127.0.0.1:{mock_port}/__xc_proxy' }};\n"
                    + platform_js
                    + "\n"
                    "const hdrs = JSON.stringify({\n"
                    "  'User-Agent': 'CustomUA',\n"
                    "  'Origin': 'https://www.xbox.com',\n"
                    "  'Authorization': 'Bearer ok'\n"
                    "});\n"
                    "global.window.xcFetchBridge(2, 'POST', 'https://xhome.gssv-play-prod.xboxlive.com/v2/login/user',\n"
                    "  hdrs, new Uint8Array([0, 65, 255]), 5000,\n"
                    "  (status, bytes, err) => {\n"
                    "    if (status !== 201 || err) process.exit(31);\n"
                    "    if (!bytes || bytes.length !== 6 || bytes[0] !== 0 || bytes[2] !== 254 || bytes[3] !== 255) process.exit(32);\n"
                    "    global.window.xcFetchBridge(3, 'GET', 'https://evil.example.com/err', '{}', null, 5000,\n"
                    "      (st2, b2, e2) => {\n"
                    "        if (st2 !== 0 || b2 !== null || e2 !== 'blocked-by-mock') process.exit(33);\n"
                    "        console.log('FETCH_DEBUG_PROXY_E2E_OK');\n"
                    "      });\n"
                    "  });\n"
                )
                r = subprocess.run([node, "-e", js_e2e_probe], capture_output=True, text=True, timeout=10)
                check(r.returncode == 0 and "FETCH_DEBUG_PROXY_E2E_OK" in r.stdout,
                      f"platform.js debug proxy E2E check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")
                check(len(received["requests"]) == 2, f"expected 2 proxy requests: {received}")
                first_req = received["requests"][0]
                check(first_req.get("path") == "/__xc_proxy", f"unexpected proxy path: {first_req}")
                p_hdrs = first_req.get("payload", {}).get("headers", {})
                check(p_hdrs.get("User-Agent") == "CustomUA" and p_hdrs.get("Origin") == "https://www.xbox.com",
                      f"proxy did not preserve full headers: {p_hdrs}")
                check(first_req.get("payload", {}).get("body_b64") == "AEH/",
                      f"proxy binary body_b64 mismatch: {first_req.get('payload')}")
            finally:
                mock_srv.shutdown()
                mock_srv.server_close()
                mock_thread.join(timeout=3.0)

            # 13. Worker-thread Tizen native socket probe: main-thread SocketsHostBindings/
            # HostResolverSync must never enable native sockets; Workers need SocketsManager
            # + HostResolverSync + value types.
            runtime_js_path = REPO / "platforms" / "tizen" / "tizen_runtime.js"
            check(runtime_js_path.is_file(), "missing tizen/tizen_runtime.js runtime probe")
            probe_js = (
                "const fs = require('fs');\n"
                "const vm = require('vm');\n"
                f"const code = fs.readFileSync({json.dumps(str(runtime_js_path))}, 'utf8');\n"
                "function run(sandbox) { vm.createContext(sandbox); vm.runInContext(code, sandbox); return sandbox; }\n"
                "const full = {\n"
                "  HostResolverSync: function () {}, AddressInfo: function () {},\n"
                "  SocketsManager: { create: function(){}, poll: function(){}, send: function(){}, recv: function(){} },\n"
                "  NetAddress: function () {}, PollFd: function () {}, PollFlags: {}, SockFlags: {}, MsgFlags: {}, ErrorCodes: {}\n"
                "};\n"
                "const mainWin = { tizentvwasm: Object.assign({ SocketsHostBindings: { create: function(){} } }, full) };\n"
                "const mainSandbox = { window: mainWin, navigator: { userAgent: 'Mozilla/5.0 (SMART-TV; Linux; Tizen 5.5)' } };\n"
                "mainSandbox.self = mainWin;\n"
                "run(mainSandbox);\n"
                "if (mainWin.xcTizenHasNativeSockets() !== false) process.exit(61);\n"
                "if (mainWin.xcTizenIsTvUserAgent() !== true) process.exit(62);\n"
                "const worker = { importScripts: function () {}, navigator: { userAgent: 'Mozilla/5.0 (SMART-TV; Linux; Tizen 5.5)' }, tizentvwasm: full };\n"
                "worker.self = worker;\n"
                "run(worker);\n"
                "if (worker.xcTizenHasNativeSockets() !== true) process.exit(63);\n"
                "if (worker.xcTizenIsTvUserAgent() !== true) process.exit(64);\n"
                "const noResolver = Object.assign({}, full); delete noResolver.HostResolverSync;\n"
                "const w2 = { importScripts: function () {}, navigator: { userAgent: 'HeadlessChrome' }, tizentvwasm: noResolver };\n"
                "w2.self = w2; run(w2);\n"
                "if (w2.xcTizenHasNativeSockets() !== false) process.exit(65);\n"
                "if (w2.xcTizenIsTvUserAgent() !== false) process.exit(66);\n"
                "const noManager = Object.assign({}, full, { SocketsHostBindings: { create: function(){} } });\n"
                "delete noManager.SocketsManager;\n"
                "const w3 = { importScripts: function () {}, navigator: { userAgent: 'HeadlessChrome' }, tizentvwasm: noManager };\n"
                "w3.self = w3; run(w3);\n"
                "if (w3.xcTizenHasNativeSockets() !== false) process.exit(67);\n"
                "const partial = Object.assign({}, full); delete partial.PollFd;\n"
                "const w4 = { importScripts: function () {}, navigator: { userAgent: 'HeadlessChrome' }, tizentvwasm: partial };\n"
                "w4.self = w4; run(w4);\n"
                "if (w4.xcTizenHasNativeSockets() !== false) process.exit(68);\n"
                "console.log('TIZEN_RUNTIME_PROBES_OK');\n"
            )
            r = subprocess.run([node, "-e", probe_js], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "TIZEN_RUNTIME_PROBES_OK" in r.stdout,
                  f"tizen_runtime.js probe failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            # 14. Real Tizen TV direct fetch fallback (only with window.tizen + Tizen UA) and
            # strict gating against desktop Chromium/E2E shim release behavior.
            direct_probe = (
                "let captured = null;\n"
                "global.location = { search: '' };\n"
                "global.document = { getElementById: () => null };\n"
                "global.window = { tizen: {}, xcTizenIsTvUserAgent: () => true };\n"
                "global.fetch = (url, init) => {\n"
                "  captured = { url: url, init: init };\n"
                "  const bytes = new Uint8Array([0, 1, 254, 255]);\n"
                "  return Promise.resolve({\n"
                "    status: 201,\n"
                "    headers: { get: function (name) { return name.toLowerCase() === 'content-length' ? '4' : null; } },\n"
                "    arrayBuffer: () => Promise.resolve(bytes.buffer)\n"
                "  });\n"
                "};\n"
                + platform_js
                + "\n"
                "global.window.xcFetchBridge(7, 'POST', 'https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode',\n"
                "  JSON.stringify({'Content-Type': 'application/x-www-form-urlencoded', 'Accept': 'application/json'}),\n"
                "  new Uint8Array([65, 66]), 5000,\n"
                "  (status, bytes, err) => {\n"
                "    if (status !== 201 || err) process.exit(71);\n"
                "    if (!bytes || bytes.length !== 4 || bytes[2] !== 254 || bytes[3] !== 255) process.exit(72);\n"
                "    if (!captured || captured.url !== 'https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode') process.exit(73);\n"
                "    if (captured.init.method !== 'POST') process.exit(74);\n"
                "    if (!(captured.init.body instanceof Uint8Array)) process.exit(75);\n"
                "    if (captured.init.headers['Content-Type'] !== 'application/x-www-form-urlencoded') process.exit(76);\n"
                "    if (captured.init.headers['Accept'] !== 'application/json') process.exit(77);\n"
                "    if (captured.init.credentials !== undefined) process.exit(78);\n"
                "    console.log('TIZEN_TV_DIRECT_FETCH_OK');\n"
                "  });\n"
            )
            r = subprocess.run([node, "-e", direct_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "TIZEN_TV_DIRECT_FETCH_OK" in r.stdout,
                  f"platform.js Tizen direct fetch check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            # 14b. Samsung mTLS credentials: includeCredentials=true sets fetch credentials
            # and XHR withCredentials, while false/omitted keeps non-credentialed behavior.
            mtls_probe = (
                "let captured = null;\n"
                "let xhr = null;\n"
                "let fetchMode = 'ok';\n"
                "global.location = { search: '' };\n"
                "global.document = { getElementById: () => null };\n"
                "global.window = { tizen: {}, xcTizenIsTvUserAgent: () => true };\n"
                "global.fetch = (url, init) => {\n"
                "  captured = { url: url, init: init };\n"
                "  if (fetchMode === 'typeerror') return Promise.reject(new TypeError('Failed to fetch'));\n"
                "  return Promise.resolve({\n"
                "    status: 200,\n"
                "    headers: { get: () => null },\n"
                "    arrayBuffer: () => Promise.resolve(new Uint8Array([65, 66]).buffer)\n"
                "  });\n"
                "};\n"
                "global.XMLHttpRequest = function () {\n"
                "  xhr = this;\n"
                "  this.headers = {};\n"
                "  this.withCredentials = undefined;\n"
                "  this.open = (m, u) => { this.method = m; this.url = u; };\n"
                "  this.setRequestHeader = (k, v) => { this.headers[k] = v; };\n"
                "  this.getResponseHeader = () => null;\n"
                "  this.abort = () => { if (this.onabort) this.onabort(); };\n"
                "  this.send = () => {\n"
                "    this.status = 200;\n"
                "    this.response = new Uint8Array([65, 66]).buffer;\n"
                "    if (this.onload) this.onload();\n"
                "  };\n"
                "};\n"
                + platform_js
                + "\n"
                "global.window.xcFetchBridge(20, 'GET', 'https://samsung-cse.example/v2/titles?mr=1', '{}', null, 5000,\n"
                "  (status, bytes, err, via) => {\n"
                "    if (status !== 200 || err || via !== 'fetch-mtls') process.exit(111);\n"
                "    if (!captured || captured.init.credentials !== 'include') process.exit(112);\n"
                "    fetchMode = 'typeerror';\n"
                "    global.window.xcFetchBridge(21, 'GET', 'https://samsung-cse.example/v2/titles?mr=1', '{}', null, 5000,\n"
                "      (st2, b2, e2, v2) => {\n"
                "        if (st2 !== 200 || e2 || v2 !== 'fetch-mtls->xhr-mtls') process.exit(113);\n"
                "        if (!xhr || xhr.withCredentials !== true) process.exit(114);\n"
                "        fetchMode = 'ok';\n"
                "        global.window.xcFetchBridge(22, 'GET', 'https://uks.core.gssv-play-prod.xboxlive.com/v2/titles',\n"
                "          '{}', null, 5000,\n"
                "          (st3, b3, e3, v3) => {\n"
                "            if (st3 !== 200 || e3 || v3 !== 'fetch') process.exit(115);\n"
                "            if (captured.init.credentials !== undefined) process.exit(116);\n"
                "            console.log('TIZEN_TV_MTLS_CREDENTIALS_OK');\n"
                "          }, false);\n"
                "      }, true);\n"
                "  }, true);\n"
            )
            r = subprocess.run([node, "-e", mtls_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "TIZEN_TV_MTLS_CREDENTIALS_OK" in r.stdout,
                  f"platform.js Tizen mTLS credentials check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            duid_probe = (
                "global.location = { search: '' };\n"
                "global.document = { getElementById: () => null };\n"
                "let tv = true;\n"
                "global.window = { tizen: {}, xcTizenIsTvUserAgent: () => tv };\n"
                + platform_js
                + "\n"
                "if (global.window.xcIsRealTizenTvRuntime() !== true) process.exit(101);\n"
                "if (global.window.xcGetSamsungTvDuid() !== '') process.exit(102);\n"
                "global.window.webapis = { productinfo: { getDuid: () => '  ABC123  ' } };\n"
                "if (global.window.xcGetSamsungTvDuid() !== 'ABC123') process.exit(103);\n"
                "global.window.webapis = { productinfo: { getDuid: () => '   ' } };\n"
                "if (global.window.xcGetSamsungTvDuid() !== '') process.exit(104);\n"
                "global.window.webapis = { productinfo: { getDuid: () => { throw new Error('no'); } } };\n"
                "if (global.window.xcGetSamsungTvDuid() !== '') process.exit(105);\n"
                "global.window.webapis = { productinfo: { getDuid: () => 12345 } };\n"
                "if (global.window.xcGetSamsungTvDuid() !== '') process.exit(106);\n"
                "global.window.webapis = { productinfo: { getDuid: () => 'DUID-NO-TV' } };\n"
                "tv = false;\n"
                "if (global.window.xcIsRealTizenTvRuntime() !== false) process.exit(107);\n"
                "if (global.window.xcGetSamsungTvDuid() !== '') process.exit(108);\n"
                "console.log('SAMSUNG_DUID_HELPER_OK');\n"
            )
            r = subprocess.run([node, "-e", duid_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "SAMSUNG_DUID_HELPER_OK" in r.stdout,
                  f"platform.js Samsung DUID helper check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            for label, window_expr, code in (
                ("e2e_shim_headless_ua", "{ tizen: {}, xcTizenIsTvUserAgent: () => false }", 81),
                ("missing_window_tizen", "{ xcTizenIsTvUserAgent: () => true }", 82),
            ):
                gate_probe = (
                    "let fetchCalled = false;\n"
                    "let xhrCalled = false;\n"
                    "global.location = { search: '' };\n"
                    "global.document = { getElementById: () => null };\n"
                    f"global.window = {window_expr};\n"
                    "global.fetch = () => { fetchCalled = true; return Promise.reject(new Error('must not fetch')); };\n"
                    "global.XMLHttpRequest = function () { xhrCalled = true; };\n"
                    + platform_js
                    + "\n"
                    "global.window.xcFetchBridge(8, 'GET', 'https://profile.xboxlive.com/test', '{}', null, 5000,\n"
                    "  (status, bytes, err) => {\n"
                    f"    if (fetchCalled || xhrCalled) process.exit({code});\n"
                    "    if (status !== 0 || bytes !== null || err !== 'debug proxy disabled') process.exit(83);\n"
                    "    console.log('TIZEN_TV_FETCH_GATED_OK');\n"
                    "  });\n"
                )
                r = subprocess.run([node, "-e", gate_probe], capture_output=True, text=True, timeout=10)
                check(r.returncode == 0 and "TIZEN_TV_FETCH_GATED_OK" in r.stdout,
                      f"platform.js Tizen fetch gating ({label}) failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            # 15. Real Tizen TV XMLHttpRequest fallback on fetch() TypeError, 16 MiB cap,
            # abort via xcFetchAbort, and no fallback after fetch() body overflow.
            xhr_probe = (
                "let xhrCalls = 0;\n"
                "let lastXhr = null;\n"
                "global.location = { search: '' };\n"
                "global.document = { getElementById: () => null };\n"
                "global.window = { tizen: {}, xcTizenIsTvUserAgent: () => true };\n"
                "let fetchMode = 'typeerror';\n"
                "global.fetch = () => {\n"
                "  if (fetchMode === 'typeerror') return Promise.reject(new TypeError('Failed to fetch'));\n"
                "  if (fetchMode === 'security') {\n"
                "    const e = new Error('CORS blocked');\n"
                "    e.name = 'SecurityError';\n"
                "    return Promise.reject(e);\n"
                "  }\n"
                "  return Promise.resolve({\n"
                "    status: 200,\n"
                "    headers: { get: (n) => n.toLowerCase() === 'content-length' ? String(16 * 1024 * 1024 + 1) : null },\n"
                "    arrayBuffer: () => Promise.resolve(new ArrayBuffer(0))\n"
                "  });\n"
                "};\n"
                "let xhrMode = 'ok';\n"
                "global.XMLHttpRequest = function () {\n"
                "  xhrCalls++;\n"
                "  lastXhr = this;\n"
                "  this.headers = {};\n"
                "  this.readyState = 0;\n"
                "  this.status = 0;\n"
                "  this.aborted = false;\n"
                "  this.open = (m, u) => { this.method = m; this.url = u; };\n"
                "  this.setRequestHeader = (k, v) => { this.headers[k] = v; };\n"
                "  this.getResponseHeader = (k) => (xhrMode === 'oversize' && k.toLowerCase() === 'content-length')\n"
                "    ? String(16 * 1024 * 1024 + 1) : null;\n"
                "  this.abort = () => { this.aborted = true; if (this.onabort) this.onabort(); };\n"
                "  this.send = () => {\n"
                "    if (xhrMode === 'ok') {\n"
                "      this.status = 200;\n"
                "      this.response = new Uint8Array([123, 125]).buffer;\n"
                "      if (this.onload) this.onload();\n"
                "    } else if (xhrMode === 'oversize') {\n"
                "      this.readyState = 2;\n"
                "      if (this.onreadystatechange) this.onreadystatechange();\n"
                "    } else if (xhrMode === 'error') {\n"
                "      if (this.onerror) this.onerror();\n"
                "    }\n"
                "  };\n"
                "};\n"
                + platform_js
                + "\n"
                "global.window.xcFetchBridge(10, 'GET', 'https://uks.core.gssv-play-prod.xboxlive.com/v2/titles',\n"
                "  JSON.stringify({'X-Gssv-Client': 'XboxComBrowser', 'Authorization': 'Bearer tok'}), null, 5000,\n"
                "  (status, bytes, err, via) => {\n"
                "    if (status !== 200 || err || via !== 'fetch->xhr' || !bytes || bytes.length !== 2 || bytes[0] !== 123) process.exit(91);\n"
                "    if (xhrCalls !== 1 || lastXhr.responseType !== 'arraybuffer') process.exit(92);\n"
                "    if (lastXhr.headers['X-Gssv-Client'] !== 'XboxComBrowser') process.exit(93);\n"
                "    if (lastXhr.withCredentials !== undefined) process.exit(109);\n"
                "    xhrMode = 'oversize';\n"
                "    global.window.xcFetchBridge(11, 'GET', 'https://uks.core.gssv-play-prod.xboxlive.com/v2/titles',\n"
                "      '{}', null, 5000,\n"
                "      (st2, b2, e2, v2) => {\n"
                "        if (st2 !== 0 || b2 !== null || e2 !== 'HTTP response body exceeds 16 MiB limit' || v2 !== 'fetch->xhr') process.exit(94);\n"
                "        xhrMode = 'hang';\n"
                "        let abortedDone = false;\n"
                "        global.window.xcFetchBridge(12, 'GET', 'https://uks.core.gssv-play-prod.xboxlive.com/v2/titles',\n"
                "          '{}', null, 5000,\n"
                "          (st3, b3, e3, v3) => {\n"
                "            abortedDone = true;\n"
                "            if (st3 !== 0 || b3 !== null || e3 !== 'cancelled' || v3 !== 'fetch->xhr') process.exit(95);\n"
                "            fetchMode = 'oversize';\n"
                "            const callsBefore = xhrCalls;\n"
                "            global.window.xcFetchBridge(13, 'GET', 'https://uks.core.gssv-play-prod.xboxlive.com/v2/titles',\n"
                "              '{}', null, 5000,\n"
                "              (st4, b4, e4, v4) => {\n"
                "                if (st4 !== 0 || b4 !== null || e4 !== 'HTTP response body exceeds 16 MiB limit' || v4 !== 'fetch') process.exit(96);\n"
                "                if (xhrCalls !== callsBefore) process.exit(97);\n"
                "                fetchMode = 'security';\n"
                "                xhrMode = 'error';\n"
                "                global.window.xcFetchBridge(14, 'POST', 'https://user.auth.xboxlive.com/user/authenticate',\n"
                "                  '{}', new Uint8Array([123, 125]), 5000,\n"
                "                  (st5, b5, e5, v5) => {\n"
                "                    if (st5 !== 0 || b5 !== null || v5 !== 'fetch->xhr') process.exit(99);\n"
                "                    if (e5 !== 'CORS blocked; XHR network error') process.exit(100);\n"
                "                    console.log('TIZEN_TV_XHR_FALLBACK_OK');\n"
                "                  });\n"
                "              });\n"
                "          });\n"
                "        setTimeout(() => {\n"
                "          global.window.xcFetchAbort(12);\n"
                "          if (!abortedDone || !lastXhr.aborted) process.exit(98);\n"
                "        }, 10);\n"
                "      });\n"
                "  });\n"
            )
            r = subprocess.run([node, "-e", xhr_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "TIZEN_TV_XHR_FALLBACK_OK" in r.stdout,
                  f"platform.js Tizen XHR fallback check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            # 16. Strict EMSS shim state machine: append before open / after close, close while
            # playing without pause, and constructing/binding a new source before SetSrc(nullptr).
            emss_probe = (
                "function FakeMediaElement() { this._src = null; }\n"
                "Object.defineProperty(FakeMediaElement.prototype, 'src', {\n"
                "  configurable: true,\n"
                "  get: function () { return this._src; },\n"
                "  set: function (v) { this._src = v; }\n"
                "});\n"
                "FakeMediaElement.prototype.play = function () { return Promise.resolve(); };\n"
                "FakeMediaElement.prototype.pause = function () {};\n"
                "let blobSeq = 0;\n"
                "global.window = {\n"
                "  HTMLMediaElement: FakeMediaElement,\n"
                "  URL: {\n"
                "    createObjectURL: () => 'blob:mock/' + (++blobSeq),\n"
                "    revokeObjectURL: () => {}\n"
                "  }\n"
                "};\n"
                "global.Blob = function () {};\n"
                + shim_js
                + "\n"
                "const w = global.window;\n"
                "const el = new FakeMediaElement();\n"
                "const s1 = new w.tizentvwasm.ElementaryMediaStreamSource(1, 0);\n"
                "if (s1.readyState !== 'detached') process.exit(121);\n"
                "let errOpenDetached = '';\n"
                "try { s1.open(() => {}); } catch (e) { errOpenDetached = e.name; }\n"
                "if (errOpenDetached !== 'InvalidStateError') process.exit(132);\n"
                "el.src = w.URL.createObjectURL(s1);\n"
                "if (s1.readyState !== 'closed') process.exit(122);\n"
                "const vt = s1.addVideoTrack({});\n"
                "let errBefore = '';\n"
                "try { vt.appendPacket({}); } catch (e) { errBefore = e.name; }\n"
                "if (errBefore !== 'AppendInvalidTrackStateError') process.exit(123);\n"
                "let errBeforeAsync = '';\n"
                "try { vt.appendPacketAsync({}); } catch (e) { errBeforeAsync = e.name; }\n"
                "if (errBeforeAsync !== 'AppendInvalidTrackStateError') process.exit(124);\n"
                "s1.open(() => {});\n"
                "if (s1.readyState !== 'open' || !vt.isOpen) process.exit(125);\n"
                "let errOpenTwice = '';\n"
                "try { s1.open(() => {}); } catch (e) { errOpenTwice = e.name; }\n"
                "if (errOpenTwice !== 'InvalidStateError') process.exit(133);\n"
                "vt.appendPacket({});\n"
                "vt.appendPacketAsync({});\n"
                "w.tizentvwasm.SideThreadElementaryMediaTrack.appendPacketSync(vt.trackId);\n"
                "el.play();\n"
                "let errClosePlaying = '';\n"
                "try { s1.close(() => {}); } catch (e) { errClosePlaying = e.name; }\n"
                "if (errClosePlaying !== 'InvalidStateError') process.exit(126);\n"
                "el.pause();\n"
                "s1.close(() => {});\n"
                "if (s1.readyState !== 'closed' || vt.isOpen) process.exit(127);\n"
                "let errAfter = '';\n"
                "try { vt.appendPacket({}); } catch (e) { errAfter = e.name; }\n"
                "if (errAfter !== 'AppendInvalidTrackStateError') process.exit(128);\n"
                "new w.tizentvwasm.ElementaryMediaStreamSource(1, 0);\n"
                "const codes = w.__xcTizenShim.emssViolations.map(v => v.code);\n"
                "for (const req of ['open_invalid_state', 'append_before_open', 'close_while_playing', 'append_after_close', 'source_constructed_while_previous_attached']) {\n"
                "  if (!codes.includes(req)) { console.error('missing', req, codes); process.exit(129); }\n"
                "}\n"
                "w.__xcTizenShim.emssViolations.length = 0;\n"
                "el.src = null;\n"
                "if (s1.readyState !== 'detached') process.exit(130);\n"
                "const s2 = new w.tizentvwasm.ElementaryMediaStreamSource(1, 0);\n"
                "el.src = w.URL.createObjectURL(s2);\n"
                "if (w.__xcTizenShim.emssViolations.length !== 0) process.exit(131);\n"
                "console.log('EMSS_STATE_MACHINE_OK');\n"
            )
            r = subprocess.run([node, "-e", emss_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "EMSS_STATE_MACHINE_OK" in r.stdout,
                  f"EMSS shim state machine check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

        # 17. Thread-safe _FreezeRegressionMock counter helper.
        mock = e2e_tizen._FreezeRegressionMock()
        check(mock.get_cloud_play_calls() == 0, "expected initial cloud_play_calls=0")
        st, _ = mock.handle("POST", "https://weu.core.gssv-play-prod.xboxlive.com/v5/sessions/cloud/play", {}, b"{}")
        check(st == 200 and mock.get_cloud_play_calls() == 1, "expected cloud_play_calls=1 after mock play")

        # 18. _check_emss_violations fails closed on missing shim, non-list, error, or violations.
        class _FakeCdp:
            def __init__(self, result):
                self._result = result

            def evaluate(self, expr, timeout=None):
                check(": null" in expr, f"EMSS probe must return null when shim missing: {expr}")
                return self._result

        for label, result, expect_ok in (
            ("empty_list_ok", ([], None), True),
            ("missing_shim_fails", (None, None), False),
            ("non_list_fails", ("bad", None), False),
            ("eval_error_fails", (None, {"text": "boom"}), False),
            ("violation_list_fails", ([{"code": "append_after_close"}], None), False),
        ):
            recorded = []
            e2e_tizen._check_emss_violations(
                _FakeCdp(result), "emss_zero_violations",
                lambda n, ok, d="": recorded.append((n, ok, d)), 5.0,
            )
            check(len(recorded) == 1 and recorded[0][1] is expect_ok,
                  f"_check_emss_violations ({label}) unexpected: {recorded}")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)

    print(f"e2e tizen harness: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
