#!/usr/bin/env python3
"""Release tool tests: prepare-release.sh and extract-release-notes.py."""
import hashlib
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
NATIVE_APP = HERE.parent
TOOLS = NATIVE_APP / "tools"
RELEASE_ID = "io.github.batjeciftci.openxcloud"
BASE_URL = "https://github.com/batjeciftci/openxcloud"


def write_repo(root, version="0.4.1", changelog=None):
    (root / "native-app" / "tools").mkdir(parents=True)
    (root / "native-app" / "webos" / "app").mkdir(parents=True)
    shutil.copy2(TOOLS / "prepare-release.sh", root / "native-app" / "tools" / "prepare-release.sh")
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


def run_prepare(root, *args):
    script = root / "native-app" / "tools" / "prepare-release.sh"
    return subprocess.run(
        [str(script), *args],
        capture_output=True,
        text=True,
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


def check_prepare_rejections(td):
    duplicate = write_repo(td / "duplicate", version="0.5.0")
    duplicate_before = {
        path: path.read_bytes()
        for path in (
            duplicate / "VERSION",
            duplicate / "CHANGELOG.md",
            duplicate / "native-app" / "webos" / "app" / "appinfo.json",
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


def main():
    with tempfile.TemporaryDirectory(prefix="xc-release-tools-") as tmp:
        td = Path(tmp)
        check_prepare_happy_path(td)
        check_prepare_rejections(td)
        check_extract_release_notes(td)


if __name__ == "__main__":
    main()
