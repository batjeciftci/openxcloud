#!/bin/bash
# Prepare a release commit: move CHANGELOG [Unreleased] entries to [X.Y.Z] and update
# VERSION, platforms/webos/app/appinfo.json, platforms/tizen/app/config.xml and the
# changelog compare links.
# Usage: release/scripts/prepare-release.sh <X.Y.Z> [--date YYYY-MM-DD]
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: release/scripts/prepare-release.sh <X.Y.Z> [--date YYYY-MM-DD]

  X.Y.Z        Strict numeric SemVer release version (no v prefix).
  --date DATE  Release date in YYYY-MM-DD form. Defaults to today UTC.

Updates VERSION, platforms/webos/app/appinfo.json, platforms/tizen/app/config.xml and
CHANGELOG.md, then prints the next release steps.
EOF
}

version=""
release_date=""
while (($# > 0)); do
    case "$1" in
        --date)
            if (($# < 2)); then
                echo "Missing value for --date" >&2
                usage >&2
                exit 2
            fi
            release_date=$2
            shift 2
            ;;
        -h|--help) usage; exit 0 ;;
        -*)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            if [[ -n $version ]]; then
                echo "Unexpected extra argument: $1" >&2
                usage >&2
                exit 2
            fi
            version=$1
            shift
            ;;
    esac
done
if [[ -z $version ]]; then
    usage >&2
    exit 2
fi
if [[ ! $version =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]]; then
    echo "Invalid version '$version': expected strict numeric SemVer X.Y.Z without a v prefix." >&2
    exit 2
fi
if [[ -z $release_date ]]; then
    release_date=$(date -u +%Y-%m-%d)
elif [[ ! $release_date =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]]; then
    echo "Invalid date '$release_date': expected YYYY-MM-DD." >&2
    exit 2
fi

script_dir=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$script_dir/../.." && pwd)

render="$script_dir/render-homebrew-description.py"
if [[ ! -f $render ]]; then
    echo "Missing Homebrew description renderer: $render" >&2
    exit 1
fi
stage=$(mktemp -d "${TMPDIR:-/tmp}/xc-prepare-release.XXXXXX")
cleanup() { rm -rf "$stage"; }
trap cleanup EXIT

python3 - "$repo" "$version" "$release_date" "$stage" <<'PY'
import datetime
import json
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

repo = Path(sys.argv[1])
new_version = sys.argv[2]
release_date = sys.argv[3]
stage = Path(sys.argv[4])


def fail(message):
    raise SystemExit(f"prepare-release.sh: {message}")


try:
    datetime.date.fromisoformat(release_date)
except ValueError:
    fail(f"invalid date {release_date!r}")

version_path = repo / "VERSION"
appinfo_path = repo / "platforms" / "webos" / "app" / "appinfo.json"
config_xml_path = repo / "platforms" / "tizen" / "app" / "config.xml"
android_manifest_path = repo / "platforms" / "android" / "app" / "src" / "main" / "AndroidManifest.xml"
changelog_path = repo / "CHANGELOG.md"
for path in (version_path, appinfo_path, config_xml_path, changelog_path):
    if not path.is_file():
        fail(f"missing required file {path}")

current_version = version_path.read_text(encoding="utf-8").strip()
if not current_version:
    fail("VERSION is empty")
if current_version == new_version:
    fail(f"VERSION is already {new_version}")

appinfo_text = appinfo_path.read_text(encoding="utf-8")
try:
    json.loads(appinfo_text)
except ValueError as exc:
    fail(f"invalid JSON in {appinfo_path}: {exc}")
appinfo_pattern = re.compile(r'("version"\s*:\s*)"[^"]*"')
updated_appinfo, replacements = appinfo_pattern.subn(r'\1"' + new_version + '"', appinfo_text, count=1)
if replacements != 1:
    fail(f"could not find version field in {appinfo_path}")
parsed_appinfo = json.loads(updated_appinfo)
if parsed_appinfo.get("version") != new_version:
    fail(f"failed to update version in {appinfo_path}")

config_xml_text = config_xml_path.read_text(encoding="utf-8")
try:
    ET.fromstring(config_xml_text)
except ET.ParseError as exc:
    fail(f"invalid XML in {config_xml_path}: {exc}")
widget_version_pattern = re.compile(r'(<widget\b[^>]*\bversion=")[^"]*(")')
updated_config_xml, config_replacements = widget_version_pattern.subn(
    r"\g<1>" + new_version + r"\g<2>", config_xml_text, count=1
)
if config_replacements != 1:
    fail(f"could not find widget version attribute in {config_xml_path}")
parsed_config_xml = ET.fromstring(updated_config_xml)
if parsed_config_xml.attrib.get("version") != new_version:
    fail(f"failed to update version in {config_xml_path}")

changelog = changelog_path.read_text(encoding="utf-8")
lines = changelog.splitlines()
unreleased_index = None
for index, line in enumerate(lines):
    if re.fullmatch(r"## \[Unreleased\]\s*", line):
        unreleased_index = index
        break
if unreleased_index is None:
    fail("CHANGELOG.md has no ## [Unreleased] section")

next_heading = None
for index in range(unreleased_index + 1, len(lines)):
    if lines[index].startswith("## ") or re.match(r"^\[[^\]]+\]:", lines[index]):
        next_heading = index
        break
if next_heading is None:
    next_heading = len(lines)

body = lines[unreleased_index + 1 : next_heading]
while body and not body[0].strip():
    body.pop(0)
while body and not body[-1].strip():
    body.pop()
if not body:
    fail("CHANGELOG.md has no entries under ## [Unreleased]")

new_lines = lines[: unreleased_index + 1]
new_lines.extend(["", f"## [{new_version}] - {release_date}", ""])
new_lines.extend(body)
new_lines.append("")
new_lines.extend(lines[next_heading:])
updated_changelog = "\n".join(new_lines).rstrip("\n") + "\n"

link_prefix = f"[{new_version}]:"
updated_changelog = re.sub(
    rf"^{re.escape(link_prefix)}[^\n]*\n?",
    "",
    updated_changelog,
    flags=re.MULTILINE,
)
unreleased_link = re.search(
    r"^\[Unreleased\]:[^\n]*$",
    updated_changelog,
    flags=re.MULTILINE,
)
default_base = "https://github.com/batjeciftci/openxcloud"
if unreleased_link:
    link_match = re.match(r"^\[Unreleased\]:\s*(\S+?)/compare/", unreleased_link.group(0))
    base = link_match.group(1) if link_match else default_base
    replacement = (
        f"[Unreleased]: {base}/compare/v{new_version}...HEAD\n"
        f"[{new_version}]: {base}/compare/v{current_version}...v{new_version}"
    )
    updated_changelog = (
        updated_changelog[: unreleased_link.start()]
        + replacement
        + updated_changelog[unreleased_link.end() :]
    )
else:
    base = default_base
    updated_changelog = updated_changelog.rstrip("\n") + (
        f"\n\n[Unreleased]: {base}/compare/v{new_version}...HEAD\n"
        f"[{new_version}]: {base}/compare/v{current_version}...v{new_version}\n"
    )

if "\u2014" in updated_changelog:
    fail("CHANGELOG.md contains a U+2014 em dash")

(stage / "VERSION").write_text(new_version + "\n", encoding="utf-8")
(stage / "appinfo.json").write_text(updated_appinfo, encoding="utf-8")
(stage / "config.xml").write_text(updated_config_xml, encoding="utf-8")
(stage / "CHANGELOG.md").write_text(updated_changelog, encoding="utf-8")

if android_manifest_path.is_file():
    manifest_text = android_manifest_path.read_text(encoding="utf-8")
    try:
        ET.fromstring(manifest_text)
    except ET.ParseError as exc:
        fail(f"invalid XML in {android_manifest_path}: {exc}")
    v_parts = [int(p) for p in new_version.split(".")]
    v_code = v_parts[0] * 10000 + v_parts[1] * 100 + v_parts[2]
    updated_manifest, n_code = re.subn(
        r'(android:versionCode=")[^"]*(")', rf'\g<1>{v_code}\g<2>', manifest_text, count=1
    )
    updated_manifest, n_name = re.subn(
        r'(android:versionName=")[^"]*(")', rf'\g<1>{new_version}\g<2>', updated_manifest, count=1
    )
    if n_code != 1 or n_name != 1:
        fail(f"could not update version attributes in {android_manifest_path}")
    ET.fromstring(updated_manifest)
    (stage / "AndroidManifest.xml").write_text(updated_manifest, encoding="utf-8")
PY

python3 "$render" --release "$version" --changelog "$stage/CHANGELOG.md" \
    --out "$stage/full_description.html"
python3 "$render" --preview --changelog "$stage/CHANGELOG.md" --base-version "$version" \
    --out "$stage/preview_full_description.html"
mkdir -p "$repo/homebrew"
mv "$stage/VERSION" "$repo/VERSION"
mv "$stage/appinfo.json" "$repo/platforms/webos/app/appinfo.json"
mv "$stage/config.xml" "$repo/platforms/tizen/app/config.xml"
if [[ -f "$stage/AndroidManifest.xml" ]]; then
    mv "$stage/AndroidManifest.xml" "$repo/platforms/android/app/src/main/AndroidManifest.xml"
fi
mv "$stage/CHANGELOG.md" "$repo/CHANGELOG.md"
mv "$stage/full_description.html" "$repo/homebrew/full_description.html"
mv "$stage/preview_full_description.html" "$repo/homebrew/preview_full_description.html"

cat <<EOF
Prepared release v$version ($release_date).

Next steps:
  git diff
  make check
  git add VERSION platforms/webos/app/appinfo.json platforms/tizen/app/config.xml platforms/android/app/src/main/AndroidManifest.xml CHANGELOG.md homebrew/full_description.html homebrew/preview_full_description.html
  git commit -m "chore(release): v$version"
  git tag v$version
  git push origin main
  git push origin v$version
EOF
