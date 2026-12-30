#!/usr/bin/env python3
"""Host-side unit tests for the containerized Android TV E2E harness."""
import json
import os
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import zipfile
import zlib
from pathlib import Path
from types import SimpleNamespace

HERE = Path(__file__).resolve().parent
HARNESS = HERE / "e2e-android.sh"
RUNNER = HERE / "e2e_android.py"

sys.path.insert(0, str(HERE))
import e2e_android  # noqa: E402

SAMPLE_RELEASE_BADGING = """\
package: name='io.github.batjeciftci.openxcloud' versionCode='100' versionName='0.4.2'
sdkVersion:'21'
targetSdkVersion:'35'
application: label='OpenXCloud' icon='res/mipmap/ic_launcher.png' banner='res/drawable-xhdpi/tv_banner.png'
launchable-activity: name='io.github.batjeciftci.openxcloud.OpenXCloudActivity'  label='OpenXCloud' icon=''
leanback-launchable-activity: name='io.github.batjeciftci.openxcloud.OpenXCloudActivity'  label='OpenXCloud' icon='' banner=''
"""

SAMPLE_DEBUG_BADGING = SAMPLE_RELEASE_BADGING + "application-debuggable\n"

SAMPLE_RELEASE_XMLTREE = """\
N: android=http://schemas.android.com/apk/res/android
  E: manifest (line=2)
    E: application (line=5)
      A: http://schemas.android.com/apk/res/android:allowBackup(0x01010280)=(type 0x12)0x0
      A: http://schemas.android.com/apk/res/android:banner(0x010103f2)=@0x7f020001
      E: activity (line=10)
        E: intent-filter (line=12)
          E: category (line=14)
            A: http://schemas.android.com/apk/res/android:name(0x01010003)="android.intent.category.LAUNCHER"
          E: category (line=15)
            A: http://schemas.android.com/apk/res/android:name(0x01010003)="android.intent.category.LEANBACK_LAUNCHER"
"""

SAMPLE_DEBUG_XMLTREE = SAMPLE_RELEASE_XMLTREE.replace(
    "allowBackup(0x01010280)=(type 0x12)0x0",
    "allowBackup(0x01010280)=false\n      A: http://schemas.android.com/apk/res/android:debuggable(0x0101000f)=true",
)


def make_apk(path, omit=(), extra=None, symlink_entry=None):
    members = {
        "AndroidManifest.xml": b"\x03\x00\x08\x00",
        "assets/ca-certificates.crt": b"-----BEGIN CERTIFICATE-----\n",
        "assets/logo.png": b"\x89PNG\r\n\x1a\n",
        "assets/fonts/DejaVuSans.ttf": b"\x00\x01\x00\x00",
        "lib/armeabi-v7a/libopenxcloud.so": b"\x7fELF",
        "lib/arm64-v8a/libopenxcloud.so": b"\x7fELF",
        "lib/x86_64/libopenxcloud.so": b"\x7fELF",
        "res/drawable-xhdpi/tv_banner.png": b"\x89PNG\r\n\x1a\n",
    }
    for key in omit:
        members.pop(key, None)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data in members.items():
            zf.writestr(name, data)
        for name, data in (extra or []):
            zf.writestr(name, data)
        if symlink_entry is not None:
            name, target = symlink_entry
            info = zipfile.ZipInfo(name)
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            zf.writestr(info, target.encode("utf-8"))


def make_fake_aapt2_runner(badging_text, xmltree_text):
    def run(cmd):
        if "badging" in cmd:
            return SimpleNamespace(returncode=0, stdout=badging_text, stderr="")
        if "xmltree" in cmd:
            return SimpleNamespace(returncode=0, stdout=xmltree_text, stderr="")
        return SimpleNamespace(returncode=1, stdout="", stderr="unexpected command")
    return run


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
                raise ValueError(f"unsupported color_type: {color_type}")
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


def expect_value_error(fn, label, substr=None):
    try:
        fn()
    except ValueError as exc:
        if substr and substr not in str(exc):
            raise AssertionError(f"{label}: expected {substr!r} in {str(exc)!r}")
        return
    raise AssertionError(f"{label}: expected ValueError")


def main():
    assert HARNESS.is_file(), "e2e-android.sh missing"
    assert RUNNER.is_file(), "e2e_android.py missing"

    with tempfile.TemporaryDirectory(prefix="xc-test-android-e2e-") as td:
        tmp = Path(td)
        apk = tmp / "OpenXCloud_0.4.2_android.apk"
        make_apk(apk)

        # Valid release APK.
        rel_meta = e2e_android.validate_apk(
            apk,
            expect_debuggable=False,
            aapt2_bin="fake-aapt2",
            cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, SAMPLE_RELEASE_XMLTREE),
        )
        assert rel_meta["manifest"]["package"] == e2e_android.APP_ID
        assert rel_meta["manifest"]["min_sdk"] == 21
        assert rel_meta["manifest"]["debuggable"] is False
        assert rel_meta["manifest"]["allow_backup"] is False
        assert rel_meta["manifest"]["has_leanback_launcher"] is True
        assert rel_meta["manifest"]["has_launcher"] is True
        assert rel_meta["manifest"]["has_banner"] is True
        assert set(rel_meta["abis"]) == set(e2e_android.REQUIRED_ABIS)

        # Valid debug APK.
        dbg_meta = e2e_android.validate_apk(
            apk,
            expect_debuggable=True,
            aapt2_bin="fake-aapt2",
            cmd_runner=make_fake_aapt2_runner(SAMPLE_DEBUG_BADGING, SAMPLE_DEBUG_XMLTREE),
        )
        assert dbg_meta["manifest"]["debuggable"] is True

        # Debuggable mismatch rejected.
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                expect_debuggable=False,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_DEBUG_BADGING, SAMPLE_DEBUG_XMLTREE),
            ),
            "release rejects debuggable",
            "debuggable=true",
        )
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                expect_debuggable=True,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, SAMPLE_RELEASE_XMLTREE),
            ),
            "debug rejects non-debuggable",
            "debuggable=false",
        )

        # Wrong package / minSdk > 21 / allowBackup=true / missing LEANBACK_LAUNCHER rejected.
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(
                    SAMPLE_RELEASE_BADGING.replace(e2e_android.APP_ID, "com.example.wrong"),
                    SAMPLE_RELEASE_XMLTREE,
                ),
            ),
            "wrong package",
            "unexpected package",
        )
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(
                    SAMPLE_RELEASE_BADGING.replace("sdkVersion:'21'", "sdkVersion:'28'"),
                    SAMPLE_RELEASE_XMLTREE,
                ),
            ),
            "minSdk > 21",
            "minSdkVersion",
        )
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(
                    SAMPLE_RELEASE_BADGING,
                    SAMPLE_RELEASE_XMLTREE.replace("0x0", "0xffffffff"),
                ),
            ),
            "allowBackup true",
            "allowBackup",
        )
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(
                    SAMPLE_RELEASE_BADGING.replace("leanback-launchable-activity:", "other:"),
                    SAMPLE_RELEASE_XMLTREE.replace("LEANBACK_LAUNCHER", "DEFAULT"),
                ),
            ),
            "missing leanback",
            "LEANBACK_LAUNCHER",
        )

        # Missing ABI / missing asset / symlink / zip traversal rejected.
        no_abi = tmp / "no-abi.apk"
        make_apk(no_abi, omit=("lib/x86_64/libopenxcloud.so",))
        expect_value_error(
            lambda: e2e_android.validate_apk(
                no_abi, aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, SAMPLE_RELEASE_XMLTREE),
            ),
            "missing abi",
            "x86_64",
        )

        no_asset = tmp / "no-asset.apk"
        make_apk(no_asset, omit=("assets/ca-certificates.crt",))
        expect_value_error(
            lambda: e2e_android.validate_apk(
                no_asset, aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, SAMPLE_RELEASE_XMLTREE),
            ),
            "missing asset",
            "ca-certificates.crt",
        )

        sym_apk = tmp / "sym.apk"
        make_apk(sym_apk, symlink_entry=("assets/evil", "/etc/passwd"))
        expect_value_error(
            lambda: e2e_android.validate_apk(
                sym_apk, aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, SAMPLE_RELEASE_XMLTREE),
            ),
            "symlink rejected",
            "symlink",
        )

        trav_apk = tmp / "trav.apk"
        make_apk(trav_apk, extra=[("../escape.txt", b"x")])
        expect_value_error(
            lambda: e2e_android.validate_apk(
                trav_apk, aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, SAMPLE_RELEASE_XMLTREE),
            ),
            "zip traversal rejected",
            "unsafe zip member",
        )

        # PNG analyzer: blank vs non-blank.
        blank_png = make_png(16, 16, lambda x, y: (0, 0, 0, 255))
        blank_stats = e2e_android.analyze_png(blank_png)
        assert blank_stats["non_blank"] is False
        assert blank_stats["width"] == 16 and blank_stats["height"] == 16

        frame_png = make_png(
            32, 24,
            lambda x, y: (20, 140, 220, 255) if x < 16 else (240, 240, 240, 255),
            filter_type=1,
        )
        frame_stats = e2e_android.analyze_png(frame_png)
        assert frame_stats["non_blank"] is True
        assert frame_stats["distinct_colors"] >= 2

        # Seed conf allowlist + symlink/JSON checks.
        seed_dir = tmp / "seed"
        (seed_dir / "cache").mkdir(parents=True)
        (seed_dir / "tokens.json").write_text('{"access_token":"secret-abc"}', encoding="utf-8")
        (seed_dir / "settings.json").write_text('{"lang":"en"}', encoding="utf-8")
        (seed_dir / "cache" / "startup.json").write_text('{"items":[]}', encoding="utf-8")
        (seed_dir / "cache" / "startup-avatar.bin").write_bytes(b"\x89PNG")
        (seed_dir / "ignored.txt").write_text("must not be loaded", encoding="utf-8")
        loaded = e2e_android.load_seed_conf(seed_dir)
        assert [p for p, _ in loaded] == list(e2e_android.SEED_ALLOWED_FILES)

        sym_seed = tmp / "sym-seed"
        sym_seed.mkdir()
        (sym_seed / "tokens.json").symlink_to(seed_dir / "tokens.json")
        expect_value_error(lambda: e2e_android.load_seed_conf(sym_seed), "seed symlink", "symlink")

        bad_json_seed = tmp / "bad-json-seed"
        bad_json_seed.mkdir()
        (bad_json_seed / "tokens.json").write_text("[]", encoding="utf-8")
        expect_value_error(lambda: e2e_android.load_seed_conf(bad_json_seed), "seed json object", "object")

        # Redaction & summary sanitization.
        redacted = e2e_android.redact_text('Authorization: Bearer secret123 {"access_token":"tok"}')
        assert "secret123" not in redacted and "tok" not in redacted
        sanitized = e2e_android.sanitize_state_for_summary({
            "screen": "home",
            "modal": "none",
            "gamertag": "PrivateTag",
            "update": {"current_version": "0.4.2"},
            "actions": [{"kind": "title", "label": "SecretGame"}, {"kind": "console", "label": "LivingRoom"}],
        })
        assert sanitized["titles_visible"] == 1
        assert sanitized["consoles_visible"] == 1
        assert "PrivateTag" not in json.dumps(sanitized)
        assert "SecretGame" not in json.dumps(sanitized)
        assert "LivingRoom" not in json.dumps(sanitized)

        # Logcat crash detector.
        crashes = e2e_android.detect_logcat_crashes(
            "I/OpenXCloud: ok\n"
            "E/AndroidRuntime: FATAL EXCEPTION: main Bearer xyz999\n"
            "E/ActivityManager: ANR in io.github.batjeciftci.openxcloud\n"
        )
        assert len(crashes) == 2
        assert "xyz999" not in crashes[0]

        # wm size parser.
        assert e2e_android.parse_wm_size("Physical size: 1920x1080\n") == (1920, 1080)
        assert e2e_android.parse_wm_size("Physical size: 1280x720\nOverride size: 1920x1080\n") == (1920, 1080)
        assert e2e_android.parse_wm_size("no size here") is None

        # Overlay presentation display dumpsys parser.
        assert e2e_android.parse_dumpsys_overlay_display(
            'OverlayDisplayAdapter:\n  mOverlays: size=1\n  DisplayDeviceInfo{"Overlay #1": 1280 x 720, FLAG_PRESENTATION}\n'
        ) is True
        assert e2e_android.parse_dumpsys_overlay_display(
            'OverlayDisplayAdapter:\n  mOverlays: size=2\n'
        ) is True
        # Empty OverlayDisplayAdapter + unrelated FLAG_PRESENTATION must NOT false-positive.
        assert e2e_android.parse_dumpsys_overlay_display(
            'OverlayDisplayAdapter:\n  mOverlays: size=0\n'
            'LocalDisplayAdapter:\n  DisplayDeviceInfo{"Built-in Screen": 1920 x 1080, FLAG_PRESENTATION}\n'
        ) is False
        assert e2e_android.parse_dumpsys_overlay_display(
            'LocalDisplayAdapter:\n  DisplayDeviceInfo{"Built-in Screen": 1920 x 1080}\n'
        ) is False

        # Release-gating DiagnosticsClient probe: refused port passes, live JSON server fails.
        sock_probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock_probe.bind(("127.0.0.1", 0))
        unused_port = sock_probe.getsockname()[1]
        sock_probe.close()
        assert e2e_android.DiagnosticsClient("127.0.0.1", unused_port).probe_refused() is True

        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", 0))
        srv.listen(1)
        live_port = srv.getsockname()[1]

        def serve_one():
            conn, _ = srv.accept()
            with conn:
                conn.recv(1024)
                conn.sendall(b'{"id":1,"ok":true}\n')
            srv.close()

        th = threading.Thread(target=serve_one, daemon=True)
        th.start()
        assert e2e_android.DiagnosticsClient("127.0.0.1", live_port).probe_refused() is False
        th.join(timeout=2.0)

        # CLI --smoke-only --dry-run works without emulator or APKs.
        res = subprocess.run(
            [sys.executable, str(RUNNER), "--smoke-only", "--dry-run", "--out", str(tmp / "out")],
            capture_output=True, text=True, check=False,
        )
        assert res.returncode == 0, res.stderr
        plan = json.loads(res.stdout)
        assert plan["smoke_only"] is True
        assert plan["profile"] == "tv"
        assert plan["avd"] == "openxcloud_tv"

        # AAOS --profile automotive selects automotive AVD default and enforces parked-app metadata.
        res_auto = subprocess.run(
            [sys.executable, str(RUNNER), "--profile", "automotive", "--smoke-only", "--dry-run", "--out", str(tmp / "out-auto")],
            capture_output=True, text=True, check=False,
        )
        assert res_auto.returncode == 0, res_auto.stderr
        plan_auto = json.loads(res_auto.stdout)
        assert plan_auto["profile"] == "automotive"
        assert plan_auto["avd"] == "openxcloud_automotive"

        auto_xmltree = SAMPLE_RELEASE_XMLTREE.replace(
            "E: activity (line=10)",
            'E: meta-data (line=9)\n'
            '        A: http://schemas.android.com/apk/res/android:name(0x01010003)="com.android.automotive"\n'
            '      E: activity (line=10)\n'
            '        E: meta-data (line=11)\n'
            '          A: http://schemas.android.com/apk/res/android:name(0x01010003)="distractionOptimized"\n'
            '          A: http://schemas.android.com/apk/res/android:value(0x01010024)=(type 0x12)0x0',
        )
        auto_apk = tmp / "OpenXCloud_0.4.2_android_auto.apk"
        make_apk(auto_apk, extra=[("res/xml/automotive_app_desc.xml", b"<automotiveApp/>")])
        auto_meta = e2e_android.validate_apk(
            auto_apk,
            expect_debuggable=False,
            aapt2_bin="fake-aapt2",
            cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, auto_xmltree),
            profile="automotive",
        )
        assert auto_meta["manifest"]["has_automotive_meta"] is True
        assert auto_meta["manifest"]["has_automotive_desc"] is True
        assert auto_meta["manifest"]["distraction_optimized"] is False

        # distractionOptimized=true must always be rejected (even in tv profile).
        expect_value_error(
            lambda: e2e_android.validate_apk(
                auto_apk,
                expect_debuggable=False,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(
                    SAMPLE_RELEASE_BADGING,
                    auto_xmltree.replace("(type 0x12)0x0", "(type 0x12)0xffffffff"),
                ),
                profile="tv",
            ),
            "distractionOptimized true rejected",
            "distractionOptimized",
        )
        # Missing automotive_app_desc.xml rejected in automotive profile.
        expect_value_error(
            lambda: e2e_android.validate_apk(
                apk,
                expect_debuggable=False,
                aapt2_bin="fake-aapt2",
                cmd_runner=make_fake_aapt2_runner(SAMPLE_RELEASE_BADGING, auto_xmltree),
                profile="automotive",
            ),
            "missing automotive_app_desc.xml",
            "automotive_app_desc.xml",
        )

        # Shell wrapper rejects conflicting --from-beanjar + --seed-conf and checks syntax.
        syntax = subprocess.run(["bash", "-n", str(HARNESS)], capture_output=True, text=True, check=False)
        assert syntax.returncode == 0, syntax.stderr
        conflict = subprocess.run(
            ["bash", str(HARNESS), "--from-beanjar", "--seed-conf", str(seed_dir)],
            capture_output=True, text=True, check=False,
        )
        assert conflict.returncode == 2

    print("test_e2e_android: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
