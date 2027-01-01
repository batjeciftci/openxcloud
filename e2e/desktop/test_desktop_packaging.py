#!/usr/bin/env python3
"""Linux Desktop & Steam Deck packaging tests: .desktop metadata, AppImage excludelist,
and staged tarball invariants."""
import fnmatch
import re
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
)


def parse_desktop_entry(path: Path):
    lines = path.read_text(encoding="utf-8").splitlines()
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
    for token in (
        "XC_TARGET_PLATFORM=desktop",
        "XC_WERROR=ON",
        "-march=x86-64",
        "usr/bin/openxcloud-desktop",
        "usr/share/openxcloud/logo.png",
        "usr/share/openxcloud/ca-certificates.crt",
        "usr/share/openxcloud/fonts/DejaVuSans.ttf",
        "io.github.batjeciftci.openxcloud.desktop",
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


def check_built_tarball_if_present():
    tarball = REPO / "dist" / f"OpenXCloud_{VERSION}_linux_x86_64.tar.gz"
    if not tarball.is_file():
        return
    patterns = parse_excludelist_patterns(BUILD_SCRIPT.read_text(encoding="utf-8"))
    prefix = f"OpenXCloud_{VERSION}_linux_x86_64/"
    with tarfile.open(tarball, "r:gz") as tf:
        names = set(tf.getnames())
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


def main():
    check_desktop_entry()
    check_build_script_contract()
    check_built_tarball_if_present()
    print("desktop-packaging: all checks passed")


if __name__ == "__main__":
    main()
