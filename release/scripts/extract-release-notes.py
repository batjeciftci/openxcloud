#!/usr/bin/env python3
"""Extract one CHANGELOG release section and append verified IPK install details.

Usage: tools/extract-release-notes.py <version> <changelog> <ipk> <manifest.json>

The manifest may be the Homebrew repository apps.json (packages[] with inline manifest) or
the single release manifest. The IPK SHA-256 and byte size must match the manifest.
"""
import hashlib
import json
import re
import sys
from pathlib import Path

RELEASE_ID = "io.github.batjeciftci.openxcloud"


def fail(message):
    raise SystemExit(f"extract-release-notes.py: {message}")


def load_manifest(path):
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        fail(f"cannot read manifest {path}: {exc}")
    if not isinstance(document, dict):
        fail(f"manifest {path} is not a JSON object")
    if "packages" in document:
        packages = document.get("packages")
        if not isinstance(packages, list):
            fail(f"manifest {path} packages must be a list")
        matches = [
            package for package in packages
            if isinstance(package, dict) and package.get("id") == RELEASE_ID
        ]
        if len(matches) != 1:
            fail(f"manifest {path} must contain exactly one {RELEASE_ID} package")
        manifest = matches[0].get("manifest")
    else:
        manifest = document
    if not isinstance(manifest, dict):
        fail(f"manifest {path} is missing the inline release manifest")
    if manifest.get("id") != RELEASE_ID:
        fail(f"manifest {path} id {manifest.get('id')!r} is not {RELEASE_ID!r}")
    return manifest


def extract_section(changelog_text, version):
    lines = changelog_text.splitlines()
    heading = re.compile(rf"^## \[{re.escape(version)}\](?:\s|$)")
    start = None
    for index, line in enumerate(lines):
        if heading.match(line):
            start = index
            break
    if start is None:
        fail(f"CHANGELOG.md has no ## [{version}] section")
    section = [lines[start]]
    for line in lines[start + 1 :]:
        if line.startswith("## ") or re.match(r"^\[[^\]]+\]:", line):
            break
        section.append(line)
    while section and not section[-1].strip():
        section.pop()
    if not any(line.strip() for line in section[1:]):
        fail(f"CHANGELOG.md ## [{version}] section is empty")
    return "\n".join(section)


def main():
    if len(sys.argv) != 5:
        fail("usage: extract-release-notes.py <version> <changelog> <ipk> <manifest.json>")
    version, changelog_arg, ipk_arg, manifest_arg = sys.argv[1:5]
    if not re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", version):
        fail(f"invalid version {version!r}: expected strict numeric SemVer X.Y.Z")
    changelog_path = Path(changelog_arg)
    ipk_path = Path(ipk_arg)
    manifest_path = Path(manifest_arg)
    try:
        changelog_text = changelog_path.read_text(encoding="utf-8")
    except OSError as exc:
        fail(f"cannot read changelog {changelog_path}: {exc}")
    if not ipk_path.is_file():
        fail(f"IPK not found: {ipk_path}")
    manifest = load_manifest(manifest_path)
    if manifest.get("version") != version:
        fail(
            f"manifest version {manifest.get('version')!r} does not match release {version!r}"
        )
    ipk_url = manifest.get("ipkUrl")
    if not isinstance(ipk_url, str) or ipk_url.rsplit("/", 1)[-1] != ipk_path.name:
        fail(
            f"manifest ipkUrl {ipk_url!r} does not match IPK filename {ipk_path.name!r}"
        )

    data = ipk_path.read_bytes()
    sha256 = hashlib.sha256(data).hexdigest()
    size = len(data)
    ipk_hash = manifest.get("ipkHash")
    expected_sha = ipk_hash.get("sha256") if isinstance(ipk_hash, dict) else None
    if expected_sha != sha256:
        fail(
            f"IPK SHA-256 mismatch: manifest {expected_sha!r}, computed {sha256!r}"
        )
    expected_size = manifest.get("ipkSize")
    if expected_size != size:
        fail(f"IPK size mismatch: manifest {expected_size!r}, computed {size!r}")
    installed_size = manifest.get("installedSize")
    if not isinstance(installed_size, int) or isinstance(installed_size, bool) or installed_size <= 0:
        fail(f"manifest installedSize {installed_size!r} is not a positive integer")

    note = extract_section(changelog_text, version)
    install = (
        "## Install\n\n"
        f"Download `{ipk_path.name}` from this release and install it through Homebrew "
        "Channel, webOS Dev Manager or `luna-send`.\n\n"
        f"- IPK: `{ipk_path.name}`\n"
        f"- SHA-256: `{sha256}`\n"
        f"- Size: `{size}` bytes\n"
        f"- Installed size: `{installed_size}` bytes\n"
        "- Upgrade: Homebrew Channel updates this app from the published `apps.json` manifest "
        "once the release is live; the app itself is notify-only and never self-downloads or "
        "self-installs."
    )
    notes = note.rstrip() + "\n\n" + install + "\n"
    if "\u2014" in notes:
        fail("release notes contain a U+2014 em dash")
    sys.stdout.write(notes)


if __name__ == "__main__":
    main()
