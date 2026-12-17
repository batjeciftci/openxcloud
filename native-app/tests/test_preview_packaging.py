#!/usr/bin/env python3
"""Packaging identity tests: side-by-side preview and release installs.

Runs the real staging, IPK, Homebrew and install scripts in an isolated fake checkout with a
stub toolchain and fake ssh; no TV, network or webOS toolchain is needed.
"""
import io
import json
import os
import shutil
import stat
import subprocess
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
NATIVE_APP = HERE.parent
TOOLS = NATIVE_APP / "tools"
VERSION = (NATIVE_APP.parent / "VERSION").read_text(encoding="utf-8").strip()
RELEASE_ID = "io.github.batjeciftci.openxcloud"
PREVIEW_ID = "io.github.batjeciftci.openxcloud.preview"
PREVIEW_TITLE = "OpenXCloud Preview"


def run(args, env):
    return subprocess.check_output([str(a) for a in args], env=env, text=True).strip()


def read_ipk(path):
    data = path.read_bytes()
    assert data[:8] == b"!<arch>\n", path
    pos = 8
    members = {}
    while pos + 60 <= len(data):
        hdr = data[pos : pos + 60]
        if hdr[58:60] != b"`\n":
            break
        name = hdr[:16].decode().strip()
        size = int(hdr[48:58].decode().strip())
        pos += 60
        members[name] = data[pos : pos + size]
        pos += size + (size % 2)
    assert "data.tar.gz" in members and "control.tar.gz" in members, path
    with tarfile.open(fileobj=io.BytesIO(members["data.tar.gz"])) as tar:
        files = {m.name: tar.extractfile(m).read() for m in tar.getmembers() if m.isfile()}
        dirs = {m.name: m for m in tar.getmembers() if m.isdir()}
    with tarfile.open(fileobj=io.BytesIO(members["control.tar.gz"])) as tar:
        control = tar.extractfile("control").read().decode("utf-8")
    return files, dirs, control


def assert_single_app(files, dirs, app_id, title):
    app_prefix = f"usr/palm/applications/{app_id}/"
    pkg_prefix = f"usr/palm/packages/{app_id}/"
    root_dirs = {"usr", "usr/palm", "usr/palm/applications", "usr/palm/packages"}
    for name in files:
        assert name.startswith(app_prefix) or name.startswith(pkg_prefix), name
    for name in dirs:
        if name in root_dirs or name in (app_prefix.rstrip("/"), pkg_prefix.rstrip("/")):
            continue
        assert name.startswith(app_prefix) or name.startswith(pkg_prefix), name
    assert app_prefix.rstrip("/") in dirs
    assert pkg_prefix.rstrip("/") in dirs
    info = json.loads(files[app_prefix + "appinfo.json"].decode("utf-8"))
    package_info = json.loads(files[pkg_prefix + "packageinfo.json"].decode("utf-8"))
    assert info["id"] == app_id
    assert info["title"] == title
    assert info["version"] == VERSION
    assert info["main"] == "bin/xcloud-native"
    assert package_info["app"] == app_id
    assert package_info["id"] == app_id
    assert package_info["loc_name"] == title
    assert package_info["version"] == VERSION
    conf = dirs[app_prefix + "conf"]
    assert stat.S_IMODE(conf.mode) == 0o1770
    assert (conf.uid, conf.gid) == (0, 5000)
    return app_prefix, info


def stage_preview_and_check(root, env, td):
    original_appinfo = (root / "webos" / "app" / "appinfo.json").read_text(encoding="utf-8")
    original_icon = (root / "webos" / "app" / "icon.png").read_bytes()
    preview_icon = (root / "tools" / "preview" / "icon.png").read_bytes()
    preview_large = (root / "tools" / "preview" / "icon_large.png").read_bytes()
    assert original_icon != preview_icon

    stage = Path(run([root / "tools" / "stage-app.sh", "--preview", VERSION, "xcloud-native"], env))
    stage_info = json.loads((stage / "appinfo.json").read_text(encoding="utf-8"))
    assert stage_info["id"] == PREVIEW_ID
    assert stage_info["title"] == PREVIEW_TITLE
    assert stage_info["version"] == VERSION
    assert (stage / "icon.png").read_bytes() == preview_icon
    assert (stage / "icon_large.png").read_bytes() == preview_large
    assert (root / "webos" / "app" / "appinfo.json").read_text(encoding="utf-8") == original_appinfo
    assert (root / "webos" / "app" / "icon.png").read_bytes() == original_icon

    preview_out = Path(td) / "preview-dist"
    preview_out.mkdir()
    preview_ipk = Path(run([root / "tools" / "make-ipk.sh", stage, preview_out], env))
    assert preview_ipk.name == f"{PREVIEW_ID}_{VERSION}_arm.ipk"
    files, dirs, control = read_ipk(preview_ipk)
    app_prefix, info = assert_single_app(files, dirs, PREVIEW_ID, PREVIEW_TITLE)
    assert info["splashBackground"] == "splash.png"
    assert files[app_prefix + "icon.png"] == preview_icon
    assert files[app_prefix + "icon_large.png"] == preview_large
    assert f"Package: {PREVIEW_ID}" in control
    assert f"Version: {VERSION}" in control
    assert f"Description: {PREVIEW_TITLE}" in control
    assert not any(n.startswith(f"usr/palm/applications/{RELEASE_ID}/") for n in list(files) + list(dirs))

    homebrew_out = Path(td) / "homebrew-preview"
    homebrew_out.mkdir()
    refused = subprocess.run(
        [str(root / "tools" / "make-homebrew.sh"), str(preview_ipk), str(homebrew_out / "apps.json")],
        env=env,
        capture_output=True,
        text=True,
    )
    assert refused.returncode != 0
    assert not list(homebrew_out.iterdir())

    # Renaming the preview IPK to the release filename must not bypass the content id check.
    renamed_dir = Path(td) / "renamed-preview"
    renamed_dir.mkdir()
    renamed_ipk = renamed_dir / f"{RELEASE_ID}_{VERSION}_arm.ipk"
    shutil.copy2(preview_ipk, renamed_ipk)
    renamed_out = Path(td) / "homebrew-renamed-preview"
    renamed_out.mkdir()
    renamed_refused = subprocess.run(
        [str(root / "tools" / "make-homebrew.sh"), str(renamed_ipk), str(renamed_out / "apps.json")],
        env=env,
        capture_output=True,
        text=True,
    )
    assert renamed_refused.returncode != 0
    assert "preview" in (renamed_refused.stdout + renamed_refused.stderr).lower()
    assert not list(renamed_out.iterdir())

    # Legacy positional suffix still stages preview identity with numeric metadata.
    legacy_stage = Path(run([root / "tools" / "stage-app.sh", f"{VERSION}-preview", "xcloud-native"], env))
    legacy_info = json.loads((legacy_stage / "appinfo.json").read_text(encoding="utf-8"))
    assert legacy_info["id"] == PREVIEW_ID
    assert legacy_info["version"] == VERSION
    return preview_ipk


def stage_release_and_check(root, env, td):
    stage = Path(run([root / "tools" / "stage-app.sh", VERSION, "xcloud-native"], env))
    stage_info = json.loads((stage / "appinfo.json").read_text(encoding="utf-8"))
    assert stage_info["id"] == RELEASE_ID
    assert stage_info["title"] == "OpenXCloud"
    assert stage_info["version"] == VERSION
    assert (stage / "icon.png").read_bytes() == (root / "webos" / "app" / "icon.png").read_bytes()
    assert (stage / "icon_large.png").read_bytes() == (
        root / "webos" / "app" / "icon_large.png"
    ).read_bytes()

    release_out = Path(td) / "release-dist"
    release_out.mkdir()
    release_ipk = Path(run([root / "tools" / "make-ipk.sh", stage, release_out], env))
    assert release_ipk.name == f"{RELEASE_ID}_{VERSION}_arm.ipk"
    files, dirs, control = read_ipk(release_ipk)
    app_prefix, _ = assert_single_app(files, dirs, RELEASE_ID, "OpenXCloud")
    assert files[app_prefix + "icon.png"] == (root / "webos" / "app" / "icon.png").read_bytes()
    assert f"Package: {RELEASE_ID}" in control
    assert not any(n.startswith(f"usr/palm/applications/{PREVIEW_ID}/") for n in list(files) + list(dirs))
    for text in (control, files[f"usr/palm/applications/{RELEASE_ID}/appinfo.json"].decode()):
        assert "preview" not in text.lower()

    homebrew_out = Path(td) / "homebrew-release"
    homebrew_out.mkdir()
    subprocess.check_call(
        [str(root / "tools" / "make-homebrew.sh"), str(release_ipk), str(homebrew_out / "apps.json")],
        env=env,
        stdout=subprocess.DEVNULL,
    )
    apps = json.loads((homebrew_out / "apps.json").read_text(encoding="utf-8"))
    manifest = json.loads((homebrew_out / f"{RELEASE_ID}.manifest.json").read_text(encoding="utf-8"))
    package = apps["packages"][0]
    assert package["id"] == RELEASE_ID
    assert package["fullDescriptionUrl"] == "full_description.html"
    assert package["manifest"]["id"] == RELEASE_ID
    assert "fullDescriptionUrl" not in package["manifest"]
    assert manifest["id"] == RELEASE_ID
    assert manifest["ipkUrl"] == release_ipk.name
    assert "fullDescriptionUrl" not in manifest
    assert PREVIEW_ID not in json.dumps(apps) + json.dumps(manifest)
    return release_ipk


def check_full_description_asset():
    html_path = NATIVE_APP / "homebrew" / "full_description.html"
    assert html_path.is_file()
    html = html_path.read_text(encoding="utf-8").strip()
    assert html
    assert "<html" in html.lower()
    assert "not affiliated with, endorsed by or sponsored by" in html.lower()
    assert "\u2014" not in html
    return html_path


def check_build_webos_version_args(root, env):
    script = root / "tools" / "build-webos.sh"
    for args in (["--preview", ""], [""]):
        result = subprocess.run([str(script), *args], env=env, capture_output=True, text=True)
        assert result.returncode == 2, (args, result.returncode, result.stdout, result.stderr)
        assert "empty positional argument" in result.stderr.lower(), result.stderr
    help_result = subprocess.run([str(script), "--help"], env=env, capture_output=True, text=True)
    assert help_result.returncode == 0, help_result.stderr
    assert "empty positional version argument is rejected" in help_result.stdout.lower()


def check_tv_install_id(root, env, td, ipk_path, expected_id):
    bin_dir = Path(td) / "bin"
    bin_dir.mkdir(exist_ok=True)
    ssh = bin_dir / "ssh"
    ssh.write_text(
        '#!/bin/sh\n'
        'printf "%s\\n" "$*" >> "$FAKE_SSH_LOG"\n'
        'cat >/dev/null\n'
        'case "$*" in\n'
        '  *luna-send*) printf "%s\\n" \'{"state":"installed"}\' ;;\n'
        'esac\n'
        'exit 0\n',
        encoding="utf-8",
    )
    ssh.chmod(0o755)
    log = Path(td) / f"ssh-{expected_id}.log"
    install_env = env.copy()
    install_env["PATH"] = f"{bin_dir}:{env['PATH']}"
    install_env["TV_HOST"] = "mock"
    install_env["FAKE_SSH_LOG"] = str(log)
    subprocess.check_call(
        [str(root / "tools" / "tv-install.sh"), str(ipk_path)],
        env=install_env,
        stdout=subprocess.DEVNULL,
    )
    calls = log.read_text(encoding="utf-8")
    assert f'"id":"{expected_id}"' in calls
    assert f'"ipkUrl":"/tmp/{ipk_path.name}"' in calls


def main():
    with tempfile.TemporaryDirectory(prefix="xc-preview-packaging-") as tmp:
        td = Path(tmp)
        work_tmp = td / "tmp"
        work_tmp.mkdir()
        root = td / "native-app"
        (root / "tools" / "preview").mkdir(parents=True)
        for name in ("stage-app.sh", "make-ipk.sh", "make-homebrew.sh", "build-webos.sh", "tv-install.sh"):
            shutil.copy2(TOOLS / name, root / "tools" / name)
        shutil.copytree(NATIVE_APP / "webos", root / "webos")
        html_path = check_full_description_asset()
        (root / "homebrew").mkdir()
        shutil.copy2(html_path, root / "homebrew" / "full_description.html")
        for name in ("icon.png", "icon_large.png"):
            shutil.copy2(TOOLS / "preview" / name, root / "tools" / "preview" / name)
        (root / "licenses").mkdir()
        (root / "licenses" / "license.txt").write_text("license\n", encoding="utf-8")
        (root / "LICENSE").write_text("license\n", encoding="utf-8")
        (root / "THIRD_PARTY_NOTICES.md").write_text("notices\n", encoding="utf-8")

        toolchain = td / "toolchain"
        (toolchain / "bin").mkdir(parents=True)
        strip = toolchain / "bin" / "arm-webos-linux-gnueabi-strip"
        strip.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        strip.chmod(0o755)
        sysroot_lib = toolchain / "arm-webos-linux-gnueabi" / "sysroot" / "usr" / "lib"
        sysroot_lib.mkdir(parents=True)
        for lib in ("libcurl.so.4", "libssl.so.1.1", "libcrypto.so.1.1", "libz.so.1", "libatomic.so.1"):
            (sysroot_lib / lib).write_bytes(lib.encode("utf-8"))
        sdl_lib = root / "third_party" / "sdl2-webos" / "lib"
        sdl_lib.mkdir(parents=True)
        (sdl_lib / "libSDL2-2.0.so.0").write_bytes(b"sdl")

        build = root / "build" / "tv-webos"
        modules = build / "ss4s" / "modules" / "lib"
        modules.mkdir(parents=True)
        (build / "xcloud-native").write_bytes(b"fake-binary")
        for module in ("ndl-webos4", "ndl-webos5"):
            (modules / f"ss4s-{module}.so").write_bytes(module.encode("utf-8"))
        (modules / "ss4s_modules.ini").write_text(
            "[ndl-webos4]\npath=ss4s-ndl-webos4.so\n"
            "[ndl-webos5]\npath=ss4s-ndl-webos5.so\n"
            "[ndl-esplayer]\npath=ignored.so\n",
            encoding="utf-8",
        )

        env = os.environ.copy()
        env.pop("PREVIEW_BUILD", None)
        env.pop("BUILD_DIR", None)
        env["WEBOS_TOOLCHAIN"] = str(toolchain)
        env["TMPDIR"] = str(work_tmp)
        env["SOURCE_DATE_EPOCH"] = "1700000000"

        check_build_webos_version_args(root, env)
        preview_ipk = stage_preview_and_check(root, env, td)
        release_ipk = stage_release_and_check(root, env, td)
        check_tv_install_id(root, env, td, preview_ipk, PREVIEW_ID)
        check_tv_install_id(root, env, td, release_ipk, RELEASE_ID)
        assert not list(work_tmp.iterdir())


if __name__ == "__main__":
    main()
