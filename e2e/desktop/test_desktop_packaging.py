#!/usr/bin/env python3
"""Cross-OS Desktop packaging tests: Linux .desktop/AppImage/tarball, macOS .app bundle
script/archive, Windows DPI manifest/script/zip invariants."""
import argparse
import fnmatch
import os
import re
import stat
import subprocess
import sys
import tarfile
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
DESKTOP_FILE = REPO / "platforms" / "desktop" / "app" / "io.github.batjeciftci.openxcloud.desktop"
WIN_MANIFEST = REPO / "platforms" / "desktop" / "app" / "openxcloud-desktop.manifest"
BUILD_SCRIPT = REPO / "release" / "scripts" / "build-desktop-linux.sh"
MACOS_BUILD_SCRIPT = REPO / "release" / "scripts" / "build-desktop-macos.sh"
WINDOWS_BUILD_SCRIPT = REPO / "release" / "scripts" / "build-desktop-windows.ps1"
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()

FORBIDDEN_NAME_BRANDS = ("xbox", "microsoft", "steam", "valve")

REQUIRED_EXCLUDED_LIB_SAMPLES = (
    "libc.so.6",
    "libm.so.6",
    "libmvec.so.1",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
    "ld-linux-x86-64.so.2",
    "libstdc++.so.6",
    "libgcc_s.so.1",
    "libGL.so.1",
    "libEGL.so.1",
    "libGLX.so.0",
    "libGLdispatch.so.0",
    "libvulkan.so.1",
    "libdrm.so.2",
    "libva.so.2",
    "libva-drm.so.2",
    "libX11.so.6",
    "libxcb.so.1",
    "libwayland-client.so.0",
    "libasound.so.2",
    "libpulse.so.0",
    "libpipewire-0.3.so.0",
    "libuuid.so.1",
    "libblkid.so.1",
    "libmount.so.1",
    "libselinux.so.1",
    "libcap.so.2",
    "libffi.so.8",
    "libpcre2-8.so.0",
    "libglib-2.0.so.0",
    "libgobject-2.0.so.0",
    "libgio-2.0.so.0",
    "libgmodule-2.0.so.0",
    "libXau.so.6",
    "libXdmcp.so.6",
    "libXrender.so.1",
    "libglapi.so.0",
    "libzstd.so.1",
    "liblzma.so.5",
)

# Libraries linked by Ubuntu 22.04 libavcodec/libavutil that MUST stay bundled:
# modern Arch/SteamOS ship libxml2.so.16 (no libxml2.so.2) and minimal hosts omit ocl-icd.
REQUIRED_NOT_EXCLUDED_LIB_SAMPLES = (
    "libxml2.so.2",
    "libOpenCL.so.1",
)


def parse_desktop_entry_text(text: str):
    lines = text.splitlines()
    assert lines and lines[0].strip() == "[Desktop Entry]", "must start with [Desktop Entry]"
    fields = {}
    for line in lines[1:]:
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        assert "=" in stripped, f"invalid desktop entry line: {line!r}"
        key, val = stripped.split("=", 1)
        fields[key.strip()] = val.strip()
    return fields


def parse_desktop_entry(path: Path):
    return parse_desktop_entry_text(path.read_text(encoding="utf-8"))


def parse_excludelist_patterns(script_text: str):
    m = re.search(r"APPIMAGE_EXCLUDELIST=\((.*?)\)", script_text, re.DOTALL)
    assert m is not None, "APPIMAGE_EXCLUDELIST array missing from build-desktop-linux.sh"
    patterns = re.findall(r'"([^"]+)"', m.group(1))
    assert patterns, "APPIMAGE_EXCLUDELIST must not be empty"
    return patterns


def check_desktop_entry():
    assert DESKTOP_FILE.is_file(), f"missing {DESKTOP_FILE}"
    fields = parse_desktop_entry(DESKTOP_FILE)
    assert fields.get("Type") == "Application"
    assert fields.get("Name") == "OpenXCloud"
    assert fields.get("Exec") == "openxcloud-desktop"
    assert fields.get("Icon") == "io.github.batjeciftci.openxcloud"
    assert fields.get("Terminal") == "false"
    assert fields.get("StartupWMClass") == "OpenXCloud"
    cats = [c for c in fields.get("Categories", "").split(";") if c]
    assert "Game" in cats, f"Categories must include Game: {cats!r}"
    name_lower = fields["Name"].lower()
    for bad in FORBIDDEN_NAME_BRANDS:
        assert bad not in name_lower, f"unexpected brand {bad!r} in Name"


def check_build_script_contract():
    assert BUILD_SCRIPT.is_file(), f"missing {BUILD_SCRIPT}"
    if os.name != "nt":
        subprocess.run(["bash", "-n", str(BUILD_SCRIPT)], check=True)
    text = BUILD_SCRIPT.read_text(encoding="utf-8")

    # Verify required staging artifacts, baseline x86-64 portability, and outputs are declared.
    assert "-march=native" not in text, "build-desktop-linux.sh must never pass -march=native"
    assert "platforms/webos" not in text, "build-desktop-linux.sh must not couple to platforms/webos"
    for token in (
        "XC_TARGET_PLATFORM=desktop",
        "XC_WERROR=ON",
        "-march=x86-64",
        "brand/openxcloud-logo.png",
        "XC_ORIG_LD_LIBRARY_PATH_SET",
        "XC_ORIG_LD_LIBRARY_PATH",
        "usr/bin/openxcloud-desktop",
        "usr/share/openxcloud/logo.png",
        "usr/share/openxcloud/ca-certificates.crt",
        "usr/share/openxcloud/fonts/DejaVuSans.ttf",
        "io.github.batjeciftci.openxcloud.desktop",
        "Exec=AppRun",
        "io.github.batjeciftci.openxcloud.png",
        "AppRun",
        "OpenXCloud_${version}_linux_x86_64",
        ".tar.gz",
        ".AppImage",
        "APPIMAGE_EXTRACT_AND_RUN=1",
        "cp -Lf",
        "od -An -tx1 -N4",
        "7f454c46",
        "bundled_lib_count",
        "bundled library lacks ELF magic",
    ):
        assert token in text, f"build-desktop-linux.sh missing expected token {token!r}"

    patterns = parse_excludelist_patterns(text)
    for sample in REQUIRED_EXCLUDED_LIB_SAMPLES:
        assert any(fnmatch.fnmatchcase(sample, pat) for pat in patterns), (
            f"APPIMAGE_EXCLUDELIST fails to exclude critical host library {sample!r}"
        )
    for sample in REQUIRED_NOT_EXCLUDED_LIB_SAMPLES:
        assert not any(fnmatch.fnmatchcase(sample, pat) for pat in patterns), (
            f"APPIMAGE_EXCLUDELIST must NOT exclude {sample!r} (required for Arch/SteamOS & non-OpenCL hosts)"
        )


def check_built_tarball(require: bool):
    tarball = REPO / "dist" / f"OpenXCloud_{VERSION}_linux_x86_64.tar.gz"
    if not tarball.is_file():
        if require:
            raise AssertionError(f"missing required tarball artifact: {tarball}")
        return
    patterns = parse_excludelist_patterns(BUILD_SCRIPT.read_text(encoding="utf-8"))
    prefix = f"OpenXCloud_{VERSION}_linux_x86_64/"
    with tarfile.open(tarball, "r:gz") as tf:
        names = set(tf.getnames())
        for rel_desktop in (
            prefix + "io.github.batjeciftci.openxcloud.desktop",
            prefix + "usr/share/applications/io.github.batjeciftci.openxcloud.desktop",
        ):
            assert rel_desktop in names, f"tarball {tarball} missing desktop entry {rel_desktop!r}"
            fh = tf.extractfile(rel_desktop)
            assert fh is not None, f"unable to read {rel_desktop!r} from {tarball}"
            staged_fields = parse_desktop_entry_text(fh.read().decode("utf-8"))
            assert staged_fields.get("Exec") == "AppRun", (
                f"staged AppDir desktop entry {rel_desktop!r} must use Exec=AppRun "
                f"(got {staged_fields.get('Exec')!r})"
            )
    required_members = (
        prefix + "AppRun",
        prefix + "io.github.batjeciftci.openxcloud.desktop",
        prefix + "io.github.batjeciftci.openxcloud.png",
        prefix + "usr/bin/openxcloud-desktop",
        prefix + "usr/share/openxcloud/logo.png",
        prefix + "usr/share/openxcloud/icon.png",
        prefix + "usr/share/openxcloud/ca-certificates.crt",
        prefix + "usr/share/openxcloud/fonts/DejaVuSans.ttf",
    )
    for member in required_members:
        assert member in names, f"tarball {tarball} missing required member {member!r}"

    lib_prefix = prefix + "usr/lib/"
    bundled_lib_count = 0
    with tarfile.open(tarball, "r:gz") as tf:
        for member in tf.getmembers():
            name = member.name
            if not name.startswith(lib_prefix) or name == lib_prefix or name.rstrip("/") == lib_prefix.rstrip("/"):
                continue
            bundled_lib_count += 1
            soname = Path(name).name
            for pat in patterns:
                assert not fnmatch.fnmatchcase(soname, pat), (
                    f"tarball {tarball} bundled excluded system library {soname!r} (matched {pat!r})"
                )
            assert member.isfile() and member.size > 0, (
                f"tarball {tarball} bundled non-regular or empty library {name!r} (size={member.size})"
            )
            fh = tf.extractfile(member)
            assert fh is not None, f"unable to read bundled library {name!r} from {tarball}"
            magic = fh.read(4)
            assert magic == b"\x7fELF", (
                f"tarball {tarball} bundled library {name!r} missing ELF magic (got {magic!r})"
            )
    assert bundled_lib_count > 0, f"tarball {tarball} has zero bundled libraries in {lib_prefix}"


def check_built_appimage(require: bool):
    appimage = REPO / "dist" / f"OpenXCloud_{VERSION}_linux_x86_64.AppImage"
    if not appimage.is_file():
        if require:
            raise AssertionError(f"missing required AppImage artifact: {appimage}")
        return
    st = os.stat(appimage)
    assert st.st_size > 1024, f"AppImage {appimage} is unexpectedly small ({st.st_size} bytes)"
    assert (st.st_mode & (stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)) != 0, (
        f"AppImage {appimage} is not marked executable"
    )
    with appimage.open("rb") as fh:
        magic = fh.read(4)
    assert magic == b"\x7fELF", f"AppImage {appimage} missing ELF header (got {magic!r})"
    if sys.platform.startswith("linux"):
        with tempfile.TemporaryDirectory(prefix="openxcloud-appimage-smoke-") as td:
            env = os.environ.copy()
            env["TMPDIR"] = td
            proc = subprocess.run(
                [str(appimage), "--appimage-extract-and-run", "--version"],
                env=env,
                capture_output=True,
                text=True,
                timeout=30,
            )
            assert proc.returncode == 0, (
                f"AppImage --appimage-extract-and-run --version failed (rc={proc.returncode}): "
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}"
            )
            expected_ver = f"OpenXCloud {VERSION}"
            assert expected_ver in proc.stdout, (
                f"AppImage --version output missing {expected_ver!r}: "
                f"stdout={proc.stdout!r} stderr={proc.stderr!r}"
            )


def check_macos_build_script_contract():
    assert MACOS_BUILD_SCRIPT.is_file(), f"missing {MACOS_BUILD_SCRIPT}"
    if os.name != "nt":
        subprocess.run(["bash", "-n", str(MACOS_BUILD_SCRIPT)], check=True)
    text = MACOS_BUILD_SCRIPT.read_text(encoding="utf-8")
    assert "codesign --force --deep" not in text, "build-desktop-macos.sh must use bottom-up codesign, not --deep"
    assert "| tar " not in text, "build-desktop-macos.sh must verify SHA-256 before extracting tarballs"
    assert "_LIBCPP_DISABLE_AVAILABILITY" not in text, "build-desktop-macos.sh must not bypass libc++ availability checks"
    for token in (
        "XC_TARGET_PLATFORM=desktop",
        "XC_WERROR=ON",
        'arm64) default_deploy_target="11.0"',
        'x86_64) default_deploy_target="10.14"',
        'export MACOSX_DEPLOYMENT_TARGET="$deploy_target"',
        'ASFLAGS="-arch ${arch} -mmacosx-version-min=${deploy_target}"',
        '--extra-objcflags="-arch ${arch} -mmacosx-version-min=${deploy_target}"',
        "unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH OBJC_INCLUDE_PATH LIBRARY_PATH CPPFLAGS",
        "-DCMAKE_NO_SYSTEM_FROM_IMPORTED=ON",
        '-DCMAKE_C_FLAGS="-I${install_prefix}/include"',
        "grep -q 'OPENSSL_NO_UI_CONSOLE'",
        "grep -q '_UI_OpenSSL'",
        "OPENSSL_SHA256=",
        "openssl-3.5.10.tar.gz",
        "darwin64-arm64-cc",
        "darwin64-x86_64-cc",
        "CURL_SHA256=",
        "curl-8.12.1.tar.gz",
        "-DCURL_USE_OPENSSL=ON",
        "-DCURL_USE_SECTRANSP=OFF",
        "libssl.a",
        "libcrypto.a",
        "libcurl.a",
        "SDL2_SHA256=",
        "FFMPEG_SHA256=",
        "DEJAVU_SHA256=",
        "ffmpeg-7.1.1.tar.xz",
        "verify_file_sha256",
        "fetch_verified_tarball",
        "OPENSSL_ROOT_DIR",
        "LC_RPATH",
        "LC_BUILD_VERSION",
        "LC_VERSION_MIN_MACOSX",
        "extract_macho_minos",
        "/usr/lib/libcurl*",
        "*/libssl*.dylib",
        "*/libcrypto*.dylib",
        "OpenXCloud.app",
        "Contents/Info.plist",
        "io.github.batjeciftci.openxcloud",
        "NSHighResolutionCapable",
        "Contents/MacOS/openxcloud-desktop",
        "Contents/Frameworks",
        "install_name_tool",
        "@executable_path/../Frameworks",
        "Contents/Resources/ca-certificates.crt",
        "Contents/Resources/fonts/DejaVuSans.ttf",
        "Contents/Resources/logo.png",
        "codesign --force --sign -",
        "--version",
        "OpenXCloud_${version}_macos_${arch}.zip",
    ):
        assert token in text, f"build-desktop-macos.sh missing expected token {token!r}"


def check_windows_manifest_and_script_contract():
    assert WIN_MANIFEST.is_file(), f"missing {WIN_MANIFEST}"
    manifest_text = WIN_MANIFEST.read_text(encoding="utf-8")
    ET.fromstring(manifest_text)
    assert "PerMonitorV2" in manifest_text, "Windows manifest must declare PerMonitorV2 DPI awareness"
    assert "dpiAware" in manifest_text, "Windows manifest must declare legacy dpiAware fallback"

    assert WINDOWS_BUILD_SCRIPT.is_file(), f"missing {WINDOWS_BUILD_SCRIPT}"
    text = WINDOWS_BUILD_SCRIPT.read_text(encoding="utf-8")
    for token in (
        "XC_TARGET_PLATFORM=desktop",
        "XC_WERROR=ON",
        ".xc-common-patches-sha",
        "Apply-PatchRequired",
        "llvm-objdump",
        "openxcloud-desktop.exe",
        "openxcloud-desktop.manifest",
        "ca-certificates.crt",
        "DejaVuSans.ttf",
        "logo.png",
        "icon.png",
        "--version",
        "OpenXCloud_${Version}_windows_x86_64",
        "Compress-Archive",
    ):
        assert token in text, f"build-desktop-windows.ps1 missing expected token {token!r}"


def check_built_macos_zip(require: bool):
    zips = sorted((REPO / "dist").glob(f"OpenXCloud_{VERSION}_macos_*.zip"))
    if not zips:
        if require:
            raise AssertionError(f"missing required macOS zip artifact under dist/ for {VERSION}")
        return
    for zp in zips:
        with zipfile.ZipFile(zp, "r") as zf:
            names = set(zf.namelist())
            for req in (
                "OpenXCloud.app/Contents/Info.plist",
                "OpenXCloud.app/Contents/MacOS/openxcloud-desktop",
                "OpenXCloud.app/Contents/Resources/logo.png",
                "OpenXCloud.app/Contents/Resources/icon.png",
                "OpenXCloud.app/Contents/Resources/ca-certificates.crt",
                "OpenXCloud.app/Contents/Resources/fonts/DejaVuSans.ttf",
            ):
                assert req in names, f"macOS zip {zp} missing required member {req!r}"
            dylibs = [
                n for n in names
                if n.startswith("OpenXCloud.app/Contents/Frameworks/") and n.endswith(".dylib")
            ]
            assert dylibs, f"macOS zip {zp} has zero bundled runtime dylibs in Contents/Frameworks/"
            for dylib in dylibs:
                base = Path(dylib).name.lower()
                assert not base.startswith(("libssl", "libcrypto", "libcurl")), (
                    f"macOS zip {zp} must statically link OpenSSL/curl, found bundled {dylib!r}"
                )
            plist_text = zf.read("OpenXCloud.app/Contents/Info.plist").decode("utf-8")
            assert "NSHighResolutionCapable" in plist_text
            assert "io.github.batjeciftci.openxcloud" in plist_text
            expected_minos = "11.0" if zp.name.endswith("_macos_arm64.zip") else "10.14"
            assert f"<string>{expected_minos}</string>" in plist_text, (
                f"macOS zip {zp} Info.plist missing expected LSMinimumSystemVersion {expected_minos}"
            )

            if sys.platform == "darwin":
                def parse_ver(v: str):
                    return tuple(int(p) for p in v.split("."))

                with tempfile.TemporaryDirectory() as td:
                    zf.extractall(td)
                    root = Path(td) / "OpenXCloud.app" / "Contents"
                    targets = [root / "MacOS" / "openxcloud-desktop"] + sorted(
                        (root / "Frameworks").glob("*.dylib")
                    )
                    for target in targets:
                        otool_deps = subprocess.check_output(
                            ["otool", "-L", str(target)], text=True
                        )
                        for line in otool_deps.splitlines()[1:]:
                            dep = line.strip().split()[0]
                            assert not dep.startswith(("/usr/lib/libcurl", "/opt/homebrew/", "/usr/local/")), (
                                f"forbidden macOS dep {dep!r} in {target.name}"
                            )
                            assert not Path(dep).name.startswith(("libssl", "libcrypto", "libcurl")), (
                                f"forbidden OpenSSL/curl dynamic dep {dep!r} in {target.name}"
                            )
                        otool_load = subprocess.check_output(
                            ["otool", "-l", str(target)], text=True
                        )
                        minos = None
                        mode = None
                        for line in otool_load.splitlines():
                            s = line.strip()
                            if s.startswith("cmd LC_BUILD_VERSION"):
                                mode = "build"
                            elif s.startswith("cmd LC_VERSION_MIN_MACOSX"):
                                mode = "min"
                            elif s.startswith("cmd LC_"):
                                mode = None
                            elif mode == "build" and s.startswith("minos "):
                                minos = s.split()[1]
                                break
                            elif mode == "min" and s.startswith("version "):
                                minos = s.split()[1]
                                break
                        assert minos is not None, f"missing Mach-O minos in {target.name}"
                        assert parse_ver(minos) <= parse_ver(expected_minos), (
                            f"Mach-O minos {minos} in {target.name} exceeds {expected_minos}"
                        )


def check_built_windows_zip(require: bool):
    zp = REPO / "dist" / f"OpenXCloud_{VERSION}_windows_x86_64.zip"
    if not zp.is_file():
        if require:
            raise AssertionError(f"missing required Windows zip artifact: {zp}")
        return
    prefix = f"OpenXCloud_{VERSION}_windows_x86_64/"
    with zipfile.ZipFile(zp, "r") as zf:
        names = {n.replace("\\", "/") for n in zf.namelist()}
        for req in (
            prefix + "openxcloud-desktop.exe",
            prefix + "openxcloud-desktop.exe.manifest",
            prefix + "logo.png",
            prefix + "icon.png",
            prefix + "ca-certificates.crt",
            prefix + "fonts/DejaVuSans.ttf",
        ):
            assert req in names, f"Windows zip {zp} missing required member {req!r}"
        dlls = [
            Path(n).name.lower() for n in names
            if n.startswith(prefix) and n.lower().endswith(".dll")
        ]
        assert dlls, f"Windows zip {zp} has zero bundled runtime DLLs"
        assert "sdl2.dll" in dlls, f"Windows zip {zp} missing bundled SDL2.dll (found {sorted(dlls)[:10]})"


def main():
    parser = argparse.ArgumentParser(description="Validate Cross-OS Desktop packaging invariants")
    parser.add_argument(
        "--require-artifacts",
        action="store_true",
        help="Fail if built Linux dist/ .tar.gz or .AppImage artifacts are missing (used in Linux CI/Release)",
    )
    parser.add_argument(
        "--require-macos-artifacts",
        action="store_true",
        help="Fail if built macOS dist/ .zip artifact is missing (used in macOS CI/Release)",
    )
    parser.add_argument(
        "--require-windows-artifacts",
        action="store_true",
        help="Fail if built Windows dist/ .zip artifact is missing (used in Windows CI/Release)",
    )
    args = parser.parse_args()
    check_desktop_entry()
    check_build_script_contract()
    check_macos_build_script_contract()
    check_windows_manifest_and_script_contract()
    check_built_tarball(args.require_artifacts)
    check_built_appimage(args.require_artifacts)
    check_built_macos_zip(args.require_macos_artifacts)
    check_built_windows_zip(args.require_windows_artifacts)
    print("desktop-packaging: all checks passed")


if __name__ == "__main__":
    main()
