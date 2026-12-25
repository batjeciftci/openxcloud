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
NATIVE_APP = HERE.parent
TOOLS = NATIVE_APP / "tools"
HARNESS = TOOLS / "e2e-tizen.sh"
RUNNER = TOOLS / "e2e_tizen.py"
CONTAINERS = TOOLS / "containers.sh"

sys.path.insert(0, str(TOOLS))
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
                           cwd=str(NATIVE_APP), capture_output=True, text=True, timeout=10)
        check(r.returncode == 0, f"--validate failed: {r.stdout} {r.stderr}")
        val_meta = json.loads(r.stdout)
        check(val_meta["config"]["version"] == "0.4.2", f"--validate metadata: {val_meta}")

        r = subprocess.run([str(HARNESS), "--dry-run", "--all-versions", "--screenshots", "--wgt", str(valid_wgt)],
                           cwd=str(NATIVE_APP), capture_output=True, text=True, timeout=10)
        check(r.returncode == 0, f"--dry-run failed: {r.stdout} {r.stderr}")
        plan = json.loads(r.stdout)
        check(plan["versions"] == ["5.5", "6.5"], f"--dry-run versions: {plan}")
        check(plan["modes"] == ["debug", "release"], f"--dry-run modes: {plan}")
        check(plan["save_screenshots"] is True, f"--dry-run screenshots: {plan}")

        r = subprocess.run([str(HARNESS), "--validate", "--wgt", str(missing_wgt)],
                           cwd=str(NATIVE_APP), capture_output=True, text=True, timeout=10)
        check(r.returncode == 2 and "missing required WGT member" in r.stderr,
              f"--validate must fail on incomplete WGT: rc={r.returncode} err={r.stderr}")

        # 6. containers.sh syntax, usage, webos alias, and stubbed tizen-* dispatch.
        r = subprocess.run(["bash", "-n", str(CONTAINERS)], capture_output=True, text=True)
        check(r.returncode == 0, f"containers.sh syntax: {r.stderr}")
        r = subprocess.run([str(CONTAINERS)], cwd=str(NATIVE_APP), capture_output=True, text=True)
        check(r.returncode == 2 and "webos" in r.stderr and "tizen-build" in r.stderr
              and "tizen-e2e" in r.stderr and "tizen-install" in r.stderr,
              f"containers.sh usage mismatch: {r.stderr}")
        tv_name = subprocess.run([str(CONTAINERS), "tv", "name"], cwd=str(NATIVE_APP),
                                 capture_output=True, text=True, check=True).stdout.strip()
        webos_name = subprocess.run([str(CONTAINERS), "webos", "name"], cwd=str(NATIVE_APP),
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
                           cwd=str(NATIVE_APP), env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"tizen-build build failed: {r.stderr}")
        r = subprocess.run([str(CONTAINERS), "tizen-e2e", "run", "--", "--all-versions", "--screenshots"],
                           cwd=str(NATIVE_APP), env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"tizen-e2e run failed: {r.stderr}")
        r = subprocess.run([str(CONTAINERS), "tizen-install", "192.168.1.50", str(valid_wgt)],
                           cwd=str(NATIVE_APP), env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"tizen-install failed: {r.stderr}")

        calls = podman_log.read_text(encoding="utf-8")
        check("tools/build-tizen.sh 0.4.2" in calls, f"tizen-build missing build-tizen.sh call: {calls}")
        check("tools/e2e-tizen.sh --all-versions --screenshots" in calls,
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
            cwd=str(NATIVE_APP),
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
        ]
        for url in allowed_urls:
            parsed, host, port, addrs = e2e_tizen.validate_proxy_url(url, resolve_fn=fake_public_dns)
            check(port == 443 and addrs == ["20.33.128.1"], f"expected allowed URL {url}: {host} {port} {addrs}")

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

        # 11. Release-mode gating of __xcSeedFiles and __xcHttpProxy in main_tizen.cpp & platform.js.
        main_cpp = (NATIVE_APP / "tizen" / "main_tizen.cpp").read_text(encoding="utf-8")
        check("window.__xcDebugRequested !== true" in main_cpp,
              "main_tizen.cpp must strictly gate __xcSeedFiles on __xcDebugRequested === true")
        check("window.__xcDebugRequested === true" in main_cpp and "__xcHttpProxy" in main_cpp,
              "main_tizen.cpp must strictly gate __xcHttpProxy on __xcDebugRequested === true")
        platform_js = (NATIVE_APP / "tizen" / "app" / "platform.js").read_text(encoding="utf-8")
        check("window.__xcDebugRequested === true" in platform_js and "__xcHttpProxy" in platform_js,
              "platform.js must strictly gate __xcHttpProxy on __xcDebugRequested === true")
        if node:
            # Verify platform.js ignores __xcHttpProxy and filters forbidden headers when xc_debug=1 is absent.
            js_probe = (
                "const calls = [];\n"
                "global.location = { search: '' };\n"
                "global.document = { getElementById: () => null };\n"
                "global.window = { __xcHttpProxy: '/__xc_proxy' };\n"
                "global.fetch = (url, init) => {\n"
                "  calls.push({ url, init });\n"
                "  return Promise.resolve({\n"
                "    status: 200,\n"
                "    headers: { get: () => null },\n"
                "    arrayBuffer: () => Promise.resolve(new Uint8Array([1, 2, 3]).buffer)\n"
                "  });\n"
                "};\n"
                + platform_js
                + "\n"
                "const hdrs = JSON.stringify({\n"
                "  'User-Agent': 'CustomUA',\n"
                "  'Origin': 'https://www.xbox.com',\n"
                "  'Referer': 'https://www.xbox.com/',\n"
                "  'Host': 'example.com',\n"
                "  'Connection': 'close',\n"
                "  'Content-Length': '5',\n"
                "  'Expect': '100-continue',\n"
                "  'Authorization': 'Bearer ok',\n"
                "  'x-xbl-contract-version': '2'\n"
                "});\n"
                "global.window.xcFetchBridge(1, 'GET', 'https://profile.xboxlive.com/test', hdrs, null, 5000,\n"
                "  (status, bytes, err) => {\n"
                "    if (status !== 200 || err || !bytes || bytes.length !== 3) process.exit(21);\n"
                "    if (calls.length !== 1) process.exit(22);\n"
                "    if (calls[0].url !== 'https://profile.xboxlive.com/test') process.exit(23);\n"
                "    const h = calls[0].init.headers;\n"
                "    if ('User-Agent' in h || 'Origin' in h || 'Referer' in h || 'Host' in h ||\n"
                "        'Connection' in h || 'Content-Length' in h || 'Expect' in h) process.exit(24);\n"
                "    if (h.Authorization !== 'Bearer ok' || h['x-xbl-contract-version'] !== '2') process.exit(25);\n"
                "    if ('body' in calls[0].init) process.exit(26);\n"
                "    console.log('FETCH_RELEASE_OK');\n"
                "  });\n"
            )
            r = subprocess.run([node, "-e", js_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "FETCH_RELEASE_OK" in r.stdout,
                  f"platform.js release gating check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")

            # Verify platform.js uses __xcHttpProxy with full unfiltered headers when xc_debug=1 is present.
            js_debug_probe = (
                "const calls = [];\n"
                "global.location = { search: '?xc_debug=1' };\n"
                "global.document = { getElementById: () => null };\n"
                "global.window = { __xcHttpProxy: '/__xc_proxy' };\n"
                "global.fetch = (url, init) => {\n"
                "  calls.push({ url, init });\n"
                "  return Promise.resolve({\n"
                "    status: 200,\n"
                "    headers: { get: (k) => (k === 'X-XC-Status' ? '201' : null) },\n"
                "    arrayBuffer: () => Promise.resolve(new Uint8Array([9, 8]).buffer)\n"
                "  });\n"
                "};\n"
                + platform_js
                + "\n"
                "const hdrs = JSON.stringify({\n"
                "  'User-Agent': 'CustomUA',\n"
                "  'Origin': 'https://www.xbox.com',\n"
                "  'Authorization': 'Bearer ok'\n"
                "});\n"
                "global.window.xcFetchBridge(2, 'POST', 'https://xhome.gssv-play-prod.xboxlive.com/v2/login/user',\n"
                "  hdrs, new Uint8Array([65, 66]), 5000,\n"
                "  (status, bytes, err) => {\n"
                "    if (status !== 201 || err || !bytes || bytes.length !== 2) process.exit(31);\n"
                "    if (calls.length !== 1 || calls[0].url !== '/__xc_proxy') process.exit(32);\n"
                "    const body = JSON.parse(calls[0].init.body);\n"
                "    if (body.headers['User-Agent'] !== 'CustomUA' || body.headers.Origin !== 'https://www.xbox.com') process.exit(33);\n"
                "    if (body.body_b64 !== 'QUI=') process.exit(34);\n"
                "    console.log('FETCH_DEBUG_PROXY_OK');\n"
                "  });\n"
            )
            r = subprocess.run([node, "-e", js_debug_probe], capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "FETCH_DEBUG_PROXY_OK" in r.stdout,
                  f"platform.js debug proxy check failed: rc={r.returncode} out={r.stdout} err={r.stderr}")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)

    print(f"e2e tizen harness: {checks} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
