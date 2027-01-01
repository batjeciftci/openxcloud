#!/usr/bin/env python3
"""Linux Desktop & Steam Deck packaging tests: .desktop metadata, AppImage excludelist,
and staged tarball + AppImage invariants."""
import argparse
import fnmatch
import os
import re
import stat
import subprocess
import tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
DESKTOP_FILE = REPO / "platforms" / "desktop" / "app" / "io.github.batjeciftci.openxcloud.desktop"
BUILD_SCRIPT = REPO / "release" / "scripts" / "build-desktop-linux.sh"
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
    for name in names:
        if not name.startswith(lib_prefix) or name == lib_prefix:
            continue
        soname = Path(name).name
        for pat in patterns:
            assert not fnmatch.fnmatchcase(soname, pat), (
                f"tarball {tarball} bundled excluded system library {soname!r} (matched {pat!r})"
            )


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


def main():
    parser = argparse.ArgumentParser(description="Validate Linux Desktop packaging invariants")
    parser.add_argument(
        "--require-artifacts",
        action="store_true",
        help="Fail if built dist/ .tar.gz or .AppImage artifacts are missing (used in CI/Release)",
    )
    args = parser.parse_args()
    check_desktop_entry()
    check_build_script_contract()
    check_built_tarball(args.require_artifacts)
    check_built_appimage(args.require_artifacts)
    print("desktop-packaging: all checks passed")


if __name__ == "__main__":
    main()
