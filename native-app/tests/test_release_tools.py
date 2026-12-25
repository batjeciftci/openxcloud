#!/usr/bin/env python3
"""Release tool tests: prepare-release.sh and extract-release-notes.py."""
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
NATIVE_APP = HERE.parent
TOOLS = NATIVE_APP / "tools"
RELEASE_ID = "io.github.batjeciftci.openxcloud"
BASE_URL = "https://github.com/batjeciftci/openxcloud"


def write_repo(root, version="0.4.1", changelog=None, config_xml=None):
    (root / "native-app" / "tools").mkdir(parents=True)
    (root / "native-app" / "webos" / "app").mkdir(parents=True)
    (root / "native-app" / "tizen" / "app").mkdir(parents=True)
    for name in ("prepare-release.sh", "render-homebrew-description.py"):
        shutil.copy2(TOOLS / name, root / "native-app" / "tools" / name)
    (root / "VERSION").write_text(version + "\n", encoding="utf-8")
    appinfo = {
        "id": RELEASE_ID,
        "version": version,
        "vendor": "batjeciftci",
        "type": "native",
        "main": "bin/xcloud-native",
        "title": "OpenXCloud",
    }
    (root / "native-app" / "webos" / "app" / "appinfo.json").write_text(
        json.dumps(appinfo, indent=4) + "\n", encoding="utf-8"
    )
    if config_xml is None:
        config_xml = (
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<widget xmlns="http://www.w3.org/ns/widgets" xmlns:tizen="http://tizen.org/ns/widgets"\n'
            f'        id="http://github.com/batjeciftci/openxcloud" version="{version}" viewmodes="maximized">\n'
            '  <tizen:application id="OpenXCloud.OpenXCloud" package="OpenXCloud" required_version="5.5"/>\n'
            '  <content src="index.html"/>\n'
            '  <name>OpenXCloud</name>\n'
            "</widget>\n"
        )
    (root / "native-app" / "tizen" / "app" / "config.xml").write_text(
        config_xml, encoding="utf-8"
    )
    if changelog is None:
        changelog = (
            "# Changelog\n\n"
            "## [Unreleased]\n\n"
            "### Added\n\n"
            "- New capability.\n\n"
            "### Fixed\n\n"
            "- Important fix.\n\n"
            "## [0.4.1] - 2026-12-25\n\n"
            "### Fixed\n\n"
            "- Previous fix.\n\n"
            f"[Unreleased]: {BASE_URL}/compare/v0.4.1...HEAD\n"
            f"[0.4.1]: {BASE_URL}/compare/v0.4.0...v0.4.1\n"
        )
    (root / "CHANGELOG.md").write_text(changelog, encoding="utf-8")
    return root


def run_prepare(root, *args, env=None):
    script = root / "native-app" / "tools" / "prepare-release.sh"
    return subprocess.run(
        [str(script), *args],
        capture_output=True,
        text=True,
        env=env,
    )


def check_prepare_happy_path(td):
    root = write_repo(td / "happy")
    result = run_prepare(root, "0.5.0", "--date", "2026-12-26")
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert (root / "VERSION").read_text(encoding="utf-8") == "0.5.0\n"
    appinfo = json.loads(
        (root / "native-app" / "webos" / "app" / "appinfo.json").read_text(encoding="utf-8")
    )
    assert appinfo["version"] == "0.5.0"
    config_xml = ET.fromstring(
        (root / "native-app" / "tizen" / "app" / "config.xml").read_text(encoding="utf-8")
    )
    assert config_xml.attrib.get("version") == "0.5.0"
    changelog = (root / "CHANGELOG.md").read_text(encoding="utf-8")
    assert (
        "## [Unreleased]\n\n"
        "## [0.5.0] - 2026-12-26\n\n"
        "### Added\n\n"
        "- New capability.\n\n"
        "### Fixed\n\n"
        "- Important fix.\n\n"
        "## [0.4.1] - 2026-12-25\n"
    ) in changelog
    assert f"[Unreleased]: {BASE_URL}/compare/v0.5.0...HEAD" in changelog
    assert f"[0.5.0]: {BASE_URL}/compare/v0.4.1...v0.5.0" in changelog
    assert f"[0.4.1]: {BASE_URL}/compare/v0.4.0...v0.4.1" in changelog
    assert changelog.count("[Unreleased]:") == 1
    assert result.stdout.count("git diff") == 1
    assert "./tests/run-host-tests.sh" in result.stdout
    assert "git commit -m" in result.stdout
    assert "git tag v0.5.0" in result.stdout
    assert "git push" in result.stdout
    assert "\u2014" not in changelog
    assert "\u2014" not in result.stdout
    full_description = (root / "homebrew" / "full_description.html").read_text(encoding="utf-8")
    preview_description = (root / "homebrew" / "preview_full_description.html").read_text(
        encoding="utf-8"
    )
    assert "<h2>What is new in 0.5.0</h2>" in full_description
    assert "New capability." in full_description
    assert "Important fix." in full_description
    assert "What is new since" not in preview_description
    assert "<h2>What is new in 0.5.0</h2>" in preview_description
    assert "New capability." in preview_description
    assert "Automated test channel" in preview_description
    assert "PREVIEW ribbon" in preview_description
    assert "native-app/tools/preview/icon_large.png" in preview_description
    assert "\u2014" not in full_description
    assert "\u2014" not in preview_description


def check_prepare_rejections(td):
    duplicate = write_repo(td / "duplicate", version="0.5.0")
    duplicate_before = {
        path: path.read_bytes()
        for path in (
            duplicate / "VERSION",
            duplicate / "CHANGELOG.md",
            duplicate / "native-app" / "webos" / "app" / "appinfo.json",
            duplicate / "native-app" / "tizen" / "app" / "config.xml",
        )
    }
    result = run_prepare(duplicate, "0.5.0", "--date", "2026-12-26")
    assert result.returncode != 0
    assert "already" in result.stderr.lower(), result.stderr
    for path, data in duplicate_before.items():
        assert path.read_bytes() == data, path

    empty_changelog = (
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "## [0.4.1] - 2026-12-25\n\n"
        "### Fixed\n\n"
        "- Previous fix.\n\n"
        f"[Unreleased]: {BASE_URL}/compare/v0.4.1...HEAD\n"
        f"[0.4.1]: {BASE_URL}/compare/v0.4.0...v0.4.1\n"
    )
    empty = write_repo(td / "empty", changelog=empty_changelog)
    empty_before = {
        path: path.read_bytes()
        for path in (
            empty / "VERSION",
            empty / "CHANGELOG.md",
            empty / "native-app" / "webos" / "app" / "appinfo.json",
            empty / "native-app" / "tizen" / "app" / "config.xml",
        )
    }
    result = run_prepare(empty, "0.5.0", "--date", "2026-12-26")
    assert result.returncode != 0
    assert "unreleased" in result.stderr.lower(), result.stderr
    for path, data in empty_before.items():
        assert path.read_bytes() == data, path

    for index, bad_version in enumerate(("v0.5.0", "0.5", "0.5.x", "01.2.3", "0.5.0.1")):
        invalid = write_repo(td / f"invalid-{index}")
        version_before = (invalid / "VERSION").read_bytes()
        result = run_prepare(invalid, bad_version, "--date", "2026-12-26")
        assert result.returncode != 0, bad_version
        assert "invalid version" in result.stderr.lower(), (bad_version, result.stderr)
        assert (invalid / "VERSION").read_bytes() == version_before

    bad_config = write_repo(
        td / "bad-config-xml",
        config_xml=(
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<widget xmlns="http://www.w3.org/ns/widgets">\n'
            '  <name>OpenXCloud</name>\n'
            "</widget>\n"
        ),
    )
    bad_config_before = {
        path: path.read_bytes()
        for path in (
            bad_config / "VERSION",
            bad_config / "CHANGELOG.md",
            bad_config / "native-app" / "webos" / "app" / "appinfo.json",
            bad_config / "native-app" / "tizen" / "app" / "config.xml",
        )
    }
    result = run_prepare(bad_config, "0.5.0", "--date", "2026-12-26")
    assert result.returncode != 0
    assert "config.xml" in result.stderr.lower(), result.stderr
    for path, data in bad_config_before.items():
        assert path.read_bytes() == data, path


def check_prepare_renderer_failures(td):
    for name, break_renderer in (
        ("missing-renderer", lambda path: path.unlink()),
        (
            "failing-renderer",
            lambda path: (
                path.write_text("#!/bin/sh\nexit 1\n", encoding="utf-8"),
                path.chmod(0o755),
            ),
        ),
    ):
        root = write_repo(td / name)
        render = root / "native-app" / "tools" / "render-homebrew-description.py"
        break_renderer(render)
        before = {
            path: path.read_bytes()
            for path in (
                root / "VERSION",
                root / "CHANGELOG.md",
                root / "native-app" / "webos" / "app" / "appinfo.json",
                root / "native-app" / "tizen" / "app" / "config.xml",
            )
        }
        tmp_root = td / f"{name}-tmp"
        tmp_root.mkdir()
        env = os.environ.copy()
        env["TMPDIR"] = str(tmp_root)
        result = run_prepare(root, "0.5.0", "--date", "2026-12-26", env=env)
        assert result.returncode != 0, (name, result.stdout, result.stderr)
        for path, data in before.items():
            assert path.read_bytes() == data, (name, path)
        assert not (root / "homebrew").exists(), name
        assert not list(tmp_root.iterdir()), (name, list(tmp_root.iterdir()))


def write_release_fixture(td, version="0.5.0"):
    root = td / "notes"
    root.mkdir()
    data = b"fake-release-ipk-bytes" * 64
    ipk = root / f"{RELEASE_ID}_{version}_arm.ipk"
    ipk.write_bytes(data)
    manifest = {
        "packages": [
            {
                "id": RELEASE_ID,
                "title": "OpenXCloud",
                "manifest": {
                    "id": RELEASE_ID,
                    "version": version,
                    "ipkUrl": f"{BASE_URL}/releases/download/v{version}/{ipk.name}",
                    "ipkHash": {"sha256": hashlib.sha256(data).hexdigest()},
                    "ipkSize": len(data),
                    "installedSize": 987654,
                },
            }
        ]
    }
    manifest_path = root / "apps.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    changelog = (
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "## [0.5.0] - 2026-12-26\n\n"
        "### Added\n\n"
        "- Release notes feature.\n\n"
        "### Fixed\n\n"
        "- Release notes fix.\n\n"
        "## [0.4.1] - 2026-12-25\n\n"
        "### Fixed\n\n"
        "- Previous release fix.\n"
    )
    changelog_path = root / "CHANGELOG.md"
    changelog_path.write_text(changelog, encoding="utf-8")
    return ipk, manifest_path, changelog_path, data


def run_extract(ipk, manifest_path, changelog_path, version="0.5.0"):
    return subprocess.run(
        [
            str(TOOLS / "extract-release-notes.py"),
            version,
            str(changelog_path),
            str(ipk),
            str(manifest_path),
        ],
        capture_output=True,
        text=True,
    )


def check_extract_release_notes(td):
    ipk, manifest_path, changelog_path, data = write_release_fixture(td)
    result = run_extract(ipk, manifest_path, changelog_path)
    assert result.returncode == 0, (result.stdout, result.stderr)
    notes = result.stdout
    assert notes.startswith("## [0.5.0] - 2026-12-26\n")
    assert "- Release notes feature." in notes
    assert "- Release notes fix." in notes
    assert "- Previous release fix." not in notes
    assert "## Install" in notes
    assert ipk.name in notes
    assert hashlib.sha256(data).hexdigest() in notes
    assert f"- Size: `{len(data)}` bytes" in notes
    assert "- Installed size: `987654` bytes" in notes
    assert "`apps.json`" in notes
    assert "Homebrew Channel" in notes
    assert "\u2014" not in notes

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    inline = manifest["packages"][0]["manifest"]

    bad_sha = json.loads(json.dumps(manifest))
    bad_sha["packages"][0]["manifest"]["ipkHash"]["sha256"] = "0" * 64
    bad_sha_path = manifest_path.parent / "bad-sha.json"
    bad_sha_path.write_text(json.dumps(bad_sha), encoding="utf-8")
    result = run_extract(ipk, bad_sha_path, changelog_path)
    assert result.returncode != 0
    assert "sha-256" in result.stderr.lower(), result.stderr

    bad_size = json.loads(json.dumps(manifest))
    bad_size["packages"][0]["manifest"]["ipkSize"] = len(data) + 1
    bad_size_path = manifest_path.parent / "bad-size.json"
    bad_size_path.write_text(json.dumps(bad_size), encoding="utf-8")
    result = run_extract(ipk, bad_size_path, changelog_path)
    assert result.returncode != 0
    assert "size" in result.stderr.lower(), result.stderr

    bad_installed = json.loads(json.dumps(manifest))
    bad_installed["packages"][0]["manifest"]["installedSize"] = 0
    bad_installed_path = manifest_path.parent / "bad-installed.json"
    bad_installed_path.write_text(json.dumps(bad_installed), encoding="utf-8")
    result = run_extract(ipk, bad_installed_path, changelog_path)
    assert result.returncode != 0
    assert "installedsize" in result.stderr.lower(), result.stderr

    result = run_extract(ipk, manifest_path, changelog_path, version="0.6.0")
    assert result.returncode != 0
    assert "0.6.0" in result.stderr

    assert inline["version"] == "0.5.0"


def run_render(*args):
    return subprocess.run(
        [str(TOOLS / "render-homebrew-description.py"), *args],
        capture_output=True,
        text=True,
    )


def check_render_release_html(td):
    root = td / "render-release"
    root.mkdir()
    changelog = root / "CHANGELOG.md"
    changelog.write_text(
        "# Changelog\n\n"
        "## [0.5.0] - 2026-12-26\n\n"
        "### Added\n\n"
        "- New <tag> & \"quotes\" with `code<&>` and it's ready.\n\n"
        "### Fixed\n\n"
        "- Fixed a bug.\n\n"
        "## [0.4.1] - 2026-12-25\n\n"
        "### Fixed\n\n"
        "- PRIOR VERSION BULLET.\n",
        encoding="utf-8",
    )
    out = root / "full_description.html"
    result = run_render(
        "--release", "0.5.0", "--changelog", str(changelog), "--out", str(out)
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    html_text = out.read_text(encoding="utf-8")
    assert "<h1>OpenXCloud</h1>" in html_text
    assert (
        "New &lt;tag&gt; &amp; &quot;quotes&quot; with <code>code&lt;&amp;&gt;</code> "
        "and it&#x27;s ready."
    ) in html_text
    assert "Fixed a bug." in html_text
    assert "PRIOR VERSION BULLET" not in html_text
    assert "What is new in 0.4.1" not in html_text
    assert "Native C++17 client with NDL/SS4S hardware decoding and Opus audio" in html_text
    disclaimer = (
        "OpenXCloud is an independent hobby and community project. It is not affiliated with, "
        "endorsed by or sponsored by Microsoft, Xbox, LG, webOS, Samsung or Tizen. All "
        "trademarks belong to their respective owners."
    )
    assert disclaimer in html_text
    h1_index = html_text.index("<h1>OpenXCloud</h1>")
    new_index = html_text.index("<h2>What is new in 0.5.0</h2>")
    about_index = html_text.index("<h2>About OpenXCloud</h2>")
    disclaimer_index = html_text.index(disclaimer)
    assert h1_index < new_index < about_index < disclaimer_index
    assert "\u2014" not in html_text

    missing = run_render(
        "--release", "9.9.9", "--changelog", str(changelog), "--out", str(root / "missing.html")
    )
    assert missing.returncode != 0
    assert "9.9.9" in missing.stderr

    empty_changelog = root / "EMPTY.md"
    empty_changelog.write_text(
        "# Changelog\n\n## [0.6.0]\n\n## [0.5.0] - 2026-12-26\n\n- Item.\n",
        encoding="utf-8",
    )
    empty = run_render(
        "--release", "0.6.0", "--changelog", str(empty_changelog), "--out", str(root / "empty.html")
    )
    assert empty.returncode != 0
    assert "empty" in empty.stderr.lower()


def check_render_preview_html(td):
    root = td / "render-preview"
    root.mkdir()
    changelog = root / "CHANGELOG.md"
    changelog.write_text(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Fixed\n\n"
        "- Unreleased only item.\n\n"
        "## [0.5.0] - 2026-12-26\n\n"
        "### Added\n\n"
        "- Stable release item.\n",
        encoding="utf-8",
    )
    out = root / "preview_full_description.html"
    result = run_render(
        "--preview",
        "--base-version",
        "0.4.1",
        "--changelog",
        str(changelog),
        "--out",
        str(out),
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    html_text = out.read_text(encoding="utf-8")
    icon = (
        '<p><img src="https://raw.githubusercontent.com/batjeciftci/openxcloud/main/'
        'native-app/tools/preview/icon_large.png" alt="OpenXCloud Preview" width="65" '
        'height="65"></p>'
    )
    assert icon in html_text
    assert "<h1>OpenXCloud Preview</h1>" in html_text
    assert "Automated test channel" in html_text
    assert "PREVIEW ribbon" in html_text
    assert "main" in html_text
    assert "preview branch" not in html_text
    assert "<h2>What is new since 0.4.1</h2>" in html_text
    assert "Unreleased only item." in html_text
    assert "Stable release item." not in html_text
    assert "\u2014" not in html_text
    assert (
        html_text.index(icon)
        < html_text.index("<h1>OpenXCloud Preview</h1>")
        < html_text.index("Automated test channel")
        < html_text.index("<h2>What is new since 0.4.1</h2>")
        < html_text.index("<h2>About OpenXCloud</h2>")
        < html_text.index("not affiliated with, endorsed by or sponsored by")
    )

    fallback_root = td / "render-preview-fallback"
    fallback_root.mkdir()
    fallback_changelog = fallback_root / "CHANGELOG.md"
    fallback_changelog.write_text(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "## [0.5.0] - 2026-12-26\n\n"
        "### Added\n\n"
        "- Fallback release item.\n",
        encoding="utf-8",
    )
    fallback_out = fallback_root / "preview_full_description.html"
    result = run_render(
        "--preview",
        "--base-version",
        "0.5.0",
        "--changelog",
        str(fallback_changelog),
        "--out",
        str(fallback_out),
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    fallback_html = fallback_out.read_text(encoding="utf-8")
    assert icon in fallback_html
    assert "<h1>OpenXCloud Preview</h1>" in fallback_html
    assert "Automated test channel" in fallback_html
    assert "PREVIEW ribbon" in fallback_html
    assert "<h2>What is new in 0.5.0</h2>" in fallback_html
    assert "What is new since" not in fallback_html
    assert "Fallback release item." in fallback_html
    assert "\u2014" not in fallback_html
    assert fallback_html.index("<h2>What is new in 0.5.0</h2>") < fallback_html.index(
        "<h2>About OpenXCloud</h2>"
    )


def main():
    with tempfile.TemporaryDirectory(prefix="xc-release-tools-") as tmp:
        td = Path(tmp)
        check_prepare_happy_path(td)
        check_prepare_rejections(td)
        check_prepare_renderer_failures(td)
        check_extract_release_notes(td)
        check_render_release_html(td)
        check_render_preview_html(td)


if __name__ == "__main__":
    main()
