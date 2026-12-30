#!/usr/bin/env python3
"""Packaging identity tests: side-by-side preview and release installs.

Runs the real staging, IPK, Homebrew and install scripts in an isolated fake checkout with a
stub toolchain and fake ssh; no TV, network or webOS toolchain is needed.
"""
import hashlib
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
REPO = HERE.parent.parent
RELEASE_SCRIPTS = REPO / "release" / "scripts"
CI_SCRIPTS = REPO / "ci" / "scripts"
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()
RELEASE_ID = "io.github.batjeciftci.openxcloud"
PREVIEW_ID = "io.github.batjeciftci.openxcloud.preview"
PREVIEW_TITLE = "OpenXCloud Preview"
BUILD_PREVIEW_SUFFIX = "preview-20261220-163000"


def next_patch_version(version):
    parts = version.split(".")
    parts[-1] = str(int(parts[-1]) + 1)
    return ".".join(parts)


NEXT_VERSION = next_patch_version(VERSION)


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


def check_preview_manifest(root, env, manifest_dir, ipk_path, expected_version):
    manifest_dir.mkdir()
    base = "https://example.test/releases/download/preview"
    subprocess.check_call(
        [
            str(root / "release" / "scripts" / "make-homebrew.sh"),
            "--preview",
            str(ipk_path),
            str(manifest_dir / "apps.json"),
            base,
        ],
        env=env,
        stdout=subprocess.DEVNULL,
    )
    apps = json.loads((manifest_dir / "apps.json").read_text(encoding="utf-8"))
    manifest = json.loads(
        (manifest_dir / f"{PREVIEW_ID}.manifest.json").read_text(encoding="utf-8")
    )
    assert [p["id"] for p in apps["packages"]] == [PREVIEW_ID]
    package = apps["packages"][0]
    assert package["title"] == PREVIEW_TITLE
    assert package["fullDescriptionUrl"] == "preview_full_description.html"
    assert package["iconUri"].endswith("/e2e/preview/icon_large.png")
    inline = package["manifest"]
    assert inline["id"] == PREVIEW_ID
    assert inline["title"] == PREVIEW_TITLE
    assert inline["version"] == expected_version
    assert inline["ipkUrl"] == f"{base}/{ipk_path.name}"
    assert inline["ipkHash"]["sha256"] == hashlib.sha256(ipk_path.read_bytes()).hexdigest()
    assert inline["ipkSize"] == ipk_path.stat().st_size
    assert "fullDescriptionUrl" not in inline
    assert manifest["id"] == PREVIEW_ID
    assert manifest["version"] == expected_version
    assert manifest["ipkUrl"] == ipk_path.name
    assert manifest["iconUri"] == package["iconUri"]
    assert "fullDescriptionUrl" not in manifest


def assert_single_app(files, dirs, app_id, title, expected_version):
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
    assert info["version"] == expected_version
    assert info["main"] == "bin/xcloud-native"
    assert info["noSplashOnLaunch"] is True
    assert info["spinnerOnLaunch"] is False
    assert info["bgColor"] == "#000000"
    assert "splashBackground" not in info
    assert app_prefix + "splash.png" not in files
    assert package_info["app"] == app_id
    assert package_info["id"] == app_id
    assert package_info["loc_name"] == title
    assert package_info["version"] == expected_version
    conf = dirs[app_prefix + "conf"]
    assert stat.S_IMODE(conf.mode) == 0o1770
    assert (conf.uid, conf.gid, conf.uname, conf.gname) == (0, 5000, "root", "5000")
    return app_prefix, info


def stage_preview_and_check(root, env, td):
    original_appinfo = (root / "platforms" / "webos" / "app" / "appinfo.json").read_text(encoding="utf-8")
    original_assets = {
        name: (root / "platforms" / "webos" / "app" / name).read_bytes()
        for name in ("icon.png", "icon_large.png", "logo.png")
    }
    preview_assets = {
        name: (root / "e2e" / "preview" / name).read_bytes()
        for name in ("icon.png", "icon_large.png", "logo.png")
    }
    for name in preview_assets:
        assert original_assets[name] != preview_assets[name], name

    stage = Path(run([root / "release" / "scripts" / "stage-app.sh", "--preview", NEXT_VERSION, "xcloud-native"], env))
    stage_info = json.loads((stage / "appinfo.json").read_text(encoding="utf-8"))
    expected_ca = Path(env["CA_BUNDLE_SRC"]).read_bytes()
    assert (stage / "ca-certificates.crt").read_bytes() == expected_ca
    assert stage_info["id"] == PREVIEW_ID
    assert stage_info["title"] == PREVIEW_TITLE
    assert stage_info["version"] == NEXT_VERSION
    for name in preview_assets:
        assert (stage / name).read_bytes() == preview_assets[name], name
        assert (root / "platforms" / "webos" / "app" / name).read_bytes() == original_assets[name], name
    assert (root / "platforms" / "webos" / "app" / "appinfo.json").read_text(encoding="utf-8") == original_appinfo

    preview_out = Path(td) / "preview-dist"
    preview_out.mkdir()
    preview_ipk = Path(run([root / "release" / "scripts" / "make-ipk.sh", stage, preview_out], env))
    assert preview_ipk.name == f"{PREVIEW_ID}_{NEXT_VERSION}_arm.ipk"
    files, dirs, control = read_ipk(preview_ipk)
    app_prefix, info = assert_single_app(files, dirs, PREVIEW_ID, PREVIEW_TITLE, NEXT_VERSION)
    for name in preview_assets:
        assert files[app_prefix + name] == preview_assets[name], name
    assert files[app_prefix + "ca-certificates.crt"] == expected_ca
    for module in ("ndl-webos4", "ndl-webos5", "lgnc", "pulse"):
        assert files[app_prefix + f"lib/ss4s-{module}.so"] == module.encode("utf-8"), module
    staged_ini = files[app_prefix + "lib/ss4s_modules.ini"].decode("utf-8")
    for module in ("ndl-webos4", "ndl-webos5", "lgnc", "pulse"):
        assert f"[{module}]" in staged_ini, module
    assert "[ndl-esplayer]" not in staged_ini
    assert f"Package: {PREVIEW_ID}" in control
    assert f"Version: {NEXT_VERSION}" in control
    assert f"Description: {PREVIEW_TITLE}" in control
    assert not any(n.startswith(f"usr/palm/applications/{RELEASE_ID}/") for n in list(files) + list(dirs))

    homebrew_out = Path(td) / "homebrew-preview"
    homebrew_out.mkdir()
    refused = subprocess.run(
        [str(root / "release" / "scripts" / "make-homebrew.sh"), str(preview_ipk), str(homebrew_out / "apps.json")],
        env=env,
        capture_output=True,
        text=True,
    )
    assert refused.returncode != 0
    assert not list(homebrew_out.iterdir())

    # Renaming the preview IPK to the release filename must not bypass the content id check.
    renamed_dir = Path(td) / "renamed-preview"
    renamed_dir.mkdir()
    renamed_ipk = renamed_dir / f"{RELEASE_ID}_{NEXT_VERSION}_arm.ipk"
    shutil.copy2(preview_ipk, renamed_ipk)
    renamed_out = Path(td) / "homebrew-renamed-preview"
    renamed_out.mkdir()
    renamed_refused = subprocess.run(
        [str(root / "release" / "scripts" / "make-homebrew.sh"), str(renamed_ipk), str(renamed_out / "apps.json")],
        env=env,
        capture_output=True,
        text=True,
    )
    assert renamed_refused.returncode != 0
    assert "preview" in (renamed_refused.stdout + renamed_refused.stderr).lower()
    assert not list(renamed_out.iterdir())

    check_preview_manifest(root, env, Path(td) / "homebrew-preview-channel", preview_ipk, NEXT_VERSION)

    # A legacy positional -preview suffix is stripped from numeric metadata.
    legacy_stage = Path(run([root / "release" / "scripts" / "stage-app.sh", f"{NEXT_VERSION}-preview", "xcloud-native"], env))
    legacy_info = json.loads((legacy_stage / "appinfo.json").read_text(encoding="utf-8"))
    assert legacy_info["id"] == PREVIEW_ID
    assert legacy_info["version"] == NEXT_VERSION
    return preview_ipk


def stage_release_and_check(root, env, td):
    stage = Path(run([root / "release" / "scripts" / "stage-app.sh", VERSION, "xcloud-native"], env))
    stage_info = json.loads((stage / "appinfo.json").read_text(encoding="utf-8"))
    expected_ca = Path(env["CA_BUNDLE_SRC"]).read_bytes()
    assert (stage / "ca-certificates.crt").read_bytes() == expected_ca
    assert stage_info["id"] == RELEASE_ID
    assert stage_info["title"] == "OpenXCloud"
    assert stage_info["version"] == VERSION
    for name in ("icon.png", "icon_large.png", "logo.png"):
        assert (stage / name).read_bytes() == (root / "platforms" / "webos" / "app" / name).read_bytes(), name

    release_out = Path(td) / "release-dist"
    release_out.mkdir()
    release_ipk = Path(run([root / "release" / "scripts" / "make-ipk.sh", stage, release_out], env))
    assert release_ipk.name == f"{RELEASE_ID}_{VERSION}_arm.ipk"
    files, dirs, control = read_ipk(release_ipk)
    app_prefix, _ = assert_single_app(files, dirs, RELEASE_ID, "OpenXCloud", VERSION)
    for name in ("icon.png", "icon_large.png", "logo.png"):
        assert files[app_prefix + name] == (root / "platforms" / "webos" / "app" / name).read_bytes(), name
    assert files[app_prefix + "ca-certificates.crt"] == expected_ca
    for module in ("ndl-webos4", "ndl-webos5", "lgnc", "pulse"):
        assert files[app_prefix + f"lib/ss4s-{module}.so"] == module.encode("utf-8"), module
    staged_ini = files[app_prefix + "lib/ss4s_modules.ini"].decode("utf-8")
    for module in ("ndl-webos4", "ndl-webos5", "lgnc", "pulse"):
        assert f"[{module}]" in staged_ini, module
    assert "[ndl-esplayer]" not in staged_ini
    assert f"Package: {RELEASE_ID}" in control
    assert not any(n.startswith(f"usr/palm/applications/{PREVIEW_ID}/") for n in list(files) + list(dirs))
    for text in (control, files[f"usr/palm/applications/{RELEASE_ID}/appinfo.json"].decode()):
        assert "preview" not in text.lower()

    homebrew_out = Path(td) / "homebrew-release"
    homebrew_out.mkdir()
    subprocess.check_call(
        [str(root / "release" / "scripts" / "make-homebrew.sh"), str(release_ipk), str(homebrew_out / "apps.json")],
        env=env,
        stdout=subprocess.DEVNULL,
    )
    apps = json.loads((homebrew_out / "apps.json").read_text(encoding="utf-8"))
    manifest = json.loads((homebrew_out / f"{RELEASE_ID}.manifest.json").read_text(encoding="utf-8"))
    package = apps["packages"][0]
    assert package["id"] == RELEASE_ID
    assert package["fullDescriptionUrl"] == "full_description.html"
    assert package["iconUri"].endswith("/platforms/webos/app/icon_large.png")
    assert package["manifest"]["id"] == RELEASE_ID
    assert "fullDescriptionUrl" not in package["manifest"]
    assert manifest["id"] == RELEASE_ID
    assert manifest["ipkUrl"] == release_ipk.name
    assert "fullDescriptionUrl" not in manifest
    assert PREVIEW_ID not in json.dumps(apps) + json.dumps(manifest)

    wrong_out = Path(td) / "homebrew-release-as-preview"
    wrong_out.mkdir()
    refused_release = subprocess.run(
        [str(root / "release" / "scripts" / "make-homebrew.sh"), "--preview", str(release_ipk), str(wrong_out / "apps.json")],
        env=env,
        capture_output=True,
        text=True,
    )
    assert refused_release.returncode != 0
    assert not list(wrong_out.iterdir())
    return release_ipk


def check_full_description_assets():
    homebrew = REPO / "homebrew"
    html_path = homebrew / "full_description.html"
    assert html_path.is_file()
    html = html_path.read_text(encoding="utf-8").strip()
    assert html
    assert "<html" in html.lower()
    assert "not affiliated with, endorsed by or sponsored by" in html.lower()
    assert "\u2014" not in html
    preview_path = homebrew / "preview_full_description.html"
    assert preview_path.is_file()
    preview = preview_path.read_text(encoding="utf-8").strip()
    assert "<html" in preview.lower()
    assert "<title>OpenXCloud Preview</title>" in preview
    assert "Automated test channel" in preview
    assert "preview branch" not in preview
    assert "main" in preview
    assert "PREVIEW ribbon" in preview
    assert "icon_large.png" in preview
    assert "not affiliated with, endorsed by or sponsored by" in preview.lower()
    assert "\u2014" not in preview
    return html_path, preview_path


def check_build_webos_version_args(root, env):
    script = root / "release" / "scripts" / "build-webos.sh"
    for args in (["--preview", ""], [""]):
        result = subprocess.run([str(script), *args], env=env, capture_output=True, text=True)
        assert result.returncode == 2, (args, result.returncode, result.stdout, result.stderr)
        assert "empty positional argument" in result.stderr.lower(), result.stderr
    help_result = subprocess.run([str(script), "--help"], env=env, capture_output=True, text=True)
    assert help_result.returncode == 0, help_result.stderr
    assert "empty positional version argument is rejected" in help_result.stdout.lower()


def check_build_webos_preview(root, env, td):
    log_path = Path(td) / "cmake-calls.log"
    build_env = env.copy()
    build_env["PREVIEW_SUFFIX"] = BUILD_PREVIEW_SUFFIX
    build_env["FAKE_CMAKE_LOG"] = str(log_path)
    result = subprocess.run(
        [str(root / "release" / "scripts" / "build-webos.sh"), "--preview"],
        env=build_env,
        capture_output=True,
        text=True,
    )
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    cmake_log = log_path.read_text(encoding="utf-8")
    preview_label = f"{NEXT_VERSION}-{BUILD_PREVIEW_SUFFIX}"
    assert f"-DXC_APP_VERSION={NEXT_VERSION}" in cmake_log, cmake_log
    assert "-DXC_PREVIEW_BUILD=1" in cmake_log, cmake_log
    assert f"-DXC_PREVIEW_LABEL={preview_label}" in cmake_log, cmake_log
    config_key = (root / "build" / "tv-webos" / ".xc-build-config").read_text(encoding="utf-8").strip()
    assert config_key.endswith(("|Release|-O2|auto", "|Release|-O2|on", "|Release|-O2|off")), config_key
    deps_stamp = (root / "third_party" / "install-webos" / ".xc-deps-flags").read_text(encoding="utf-8").strip()
    assert deps_stamp == "-O2 -DNDEBUG", deps_stamp
    common_stamp = (
        root / "third_party" / "install-webos" / ".xc-common-patches-sha"
    ).read_text(encoding="utf-8").strip()
    assert len(common_stamp) == 64, common_stamp
    preview_ipk = root / "dist" / f"{PREVIEW_ID}_{preview_label}_arm.ipk"
    assert preview_ipk.is_file(), list((root / "dist").iterdir())
    files, dirs, control = read_ipk(preview_ipk)
    _, info = assert_single_app(files, dirs, PREVIEW_ID, PREVIEW_TITLE, NEXT_VERSION)
    assert info["version"] == NEXT_VERSION
    assert f"Version: {NEXT_VERSION}" in control
    assert not (root / "dist" / "apps.json").exists()
    check_preview_manifest(root, env, Path(td) / "homebrew-built-preview", preview_ipk, NEXT_VERSION)
    return preview_ipk


def check_build_webos_release(root, env, td):
    repo_homebrew = root / "homebrew"
    sentinel = repo_homebrew / "apps.json"
    sentinel_before = sentinel.read_text(encoding="utf-8")
    build_env = env.copy()
    build_env["FAKE_CMAKE_LOG"] = str(Path(td) / "cmake-release.log")
    result = subprocess.run(
        [str(root / "release" / "scripts" / "build-webos.sh"), VERSION],
        env=build_env,
        capture_output=True,
        text=True,
    )
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    dist = root / "dist"
    assert (dist / "apps.json").is_file()
    assert (dist / f"{RELEASE_ID}.manifest.json").is_file()
    assert (dist / "full_description.html").read_text(encoding="utf-8") == (
        repo_homebrew / "full_description.html"
    ).read_text(encoding="utf-8")
    release_ipk = dist / f"{RELEASE_ID}_{VERSION}_arm.ipk"
    assert release_ipk.is_file(), list(dist.iterdir())
    apps = json.loads((dist / "apps.json").read_text(encoding="utf-8"))
    manifest = json.loads((dist / f"{RELEASE_ID}.manifest.json").read_text(encoding="utf-8"))
    package = apps["packages"][0]
    inline = package["manifest"]
    assert package["id"] == RELEASE_ID
    assert inline["version"] == VERSION
    assert inline["ipkUrl"] == (
        f"https://github.com/batjeciftci/openxcloud/releases/download/v{VERSION}/{release_ipk.name}"
    )
    assert inline["ipkHash"]["sha256"] == hashlib.sha256(release_ipk.read_bytes()).hexdigest()
    assert inline["ipkSize"] == release_ipk.stat().st_size
    assert manifest["id"] == RELEASE_ID
    assert manifest["version"] == VERSION
    assert manifest["ipkUrl"] == release_ipk.name
    assert sentinel.read_text(encoding="utf-8") == sentinel_before
    return release_ipk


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
        [str(root / "release" / "scripts" / "tv-install.sh"), str(ipk_path)],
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
        root = td / "repo"
        (root / "release" / "scripts").mkdir(parents=True)
        (root / "ci" / "scripts").mkdir(parents=True)
        (root / "e2e" / "preview").mkdir(parents=True)
        for name in ("stage-app.sh", "make-ipk.sh", "make-homebrew.sh", "build-webos.sh", "tv-install.sh"):
            shutil.copy2(RELEASE_SCRIPTS / name, root / "release" / "scripts" / name)
        shutil.copy2(CI_SCRIPTS / "build-deps.sh", root / "ci" / "scripts" / "build-deps.sh")
        shutil.copytree(REPO / "platforms" / "webos", root / "platforms" / "webos")
        shutil.copytree(REPO / "ci" / "patches", root / "ci" / "patches")
        (root / "VERSION").write_text(VERSION + "\n", encoding="utf-8")
        html_path, preview_html_path = check_full_description_assets()
        (root / "homebrew").mkdir()
        shutil.copy2(html_path, root / "homebrew" / "full_description.html")
        shutil.copy2(preview_html_path, root / "homebrew" / "preview_full_description.html")
        shutil.copy2(REPO / "homebrew" / "apps.json", root / "homebrew" / "apps.json")
        for name in ("icon.png", "icon_large.png", "logo.png"):
            shutil.copy2(HERE / name, root / "e2e" / "preview" / name)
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
        for dep in ("libdatachannel", "ss4s", "opus", "qrcodegen", "stb"):
            (root / "third_party" / dep).mkdir(parents=True, exist_ok=True)
        install_lib = root / "third_party" / "install-webos" / "lib"
        install_lib.mkdir(parents=True)
        for lib in ("libdatachannel.a", "libopus.a"):
            (install_lib / lib).write_bytes(b"archive")

        fake_bin = td / "bin"
        fake_bin.mkdir()
        fake_cmake = fake_bin / "cmake"
        fake_cmake.write_text(
            '#!/bin/sh\n'
            'printf "%s\\n" "$*" >> "$FAKE_CMAKE_LOG"\n'
            'prev=""\n'
            'for arg in "$@"; do\n'
            '  if [ "$prev" = "-B" ]; then mkdir -p "$arg"; fi\n'
            '  prev="$arg"\n'
            'done\n'
            'exit 0\n',
            encoding="utf-8",
        )
        fake_cmake.chmod(0o755)
        fake_git = fake_bin / "git"
        fake_git.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        fake_git.chmod(0o755)

        build = root / "build" / "tv-webos"
        modules = build / "ss4s" / "modules" / "lib"
        modules.mkdir(parents=True)
        (build / "xcloud-native").write_bytes(b"fake-binary")
        for module in ("ndl-webos4", "ndl-webos5", "lgnc", "pulse"):
            (modules / f"ss4s-{module}.so").write_bytes(module.encode("utf-8"))
        (modules / "ss4s_modules.ini").write_text(
            "[ndl-webos4]\npath=ss4s-ndl-webos4.so\n"
            "[ndl-webos5]\npath=ss4s-ndl-webos5.so\n"
            "[lgnc]\npath=ss4s-lgnc.so\n"
            "[pulse]\npath=ss4s-pulse.so\n"
            "[ndl-esplayer]\npath=ignored.so\n",
            encoding="utf-8",
        )

        ca_fixture = td / "ca-certificates.crt"
        ca_fixture.write_text("fixture Mozilla CA bundle\n", encoding="utf-8")
        env = os.environ.copy()
        env.pop("PREVIEW_BUILD", None)
        env.pop("PREVIEW_SUFFIX", None)
        env.pop("BUILD_DIR", None)
        env["CA_BUNDLE_SRC"] = str(ca_fixture)
        env["WEBOS_TOOLCHAIN"] = str(toolchain)
        env["TMPDIR"] = str(work_tmp)
        env["SOURCE_DATE_EPOCH"] = "1700000000"
        env["PATH"] = f"{fake_bin}:{env['PATH']}"

        check_build_webos_version_args(root, env)
        preview_ipk = stage_preview_and_check(root, env, td)
        release_ipk = stage_release_and_check(root, env, td)
        preview_build_ipk = check_build_webos_preview(root, env, td)
        check_build_webos_release(root, env, td)
        check_tv_install_id(root, env, td, preview_ipk, PREVIEW_ID)
        check_tv_install_id(root, env, td, release_ipk, RELEASE_ID)
        check_tv_install_id(root, env, td, preview_build_ipk, PREVIEW_ID)
        assert not list(work_tmp.iterdir())


if __name__ == "__main__":
    main()
