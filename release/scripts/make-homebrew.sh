#!/bin/bash
# Write a webosbrew Homebrew repo manifest (apps.json) for a built .ipk.
# Usage: release/scripts/make-homebrew.sh [--preview] <ipk> <out.json> [ipk-url-base]
# Default mode writes the release manifest for io.github.batjeciftci.openxcloud and refuses
# preview app ids. --preview writes the separate OpenXCloud Preview channel manifest for
# io.github.batjeciftci.openxcloud.preview only; it refuses release IPKs. Preview IPK filenames
# may carry the staged -preview-... suffix while metadata stays the numeric version.
# ipkUrl defaults to the GitHub release asset URL for the version in the IPK filename (or
# the rolling preview prerelease for --preview); pass a URL base to override it.
set -euo pipefail

preview=0
if [[ ${1:-} == --preview ]]; then
    preview=1
    shift
fi
if (($# < 2 || $# > 3)); then
    echo "usage: tools/make-homebrew.sh [--preview] <ipk> <out.json> [ipk-url-base]" >&2
    exit 2
fi
ipk=$1
out=$2
base=${3:-}
here=$(cd "$(dirname "$0")/../.." && pwd)

python3 - "$ipk" "$out" "$here/platforms/webos/app/appinfo.json" "$base" "$preview" <<'PY'
import hashlib, io, json, os, re, sys, tarfile

RELEASE_ID = "io.github.batjeciftci.openxcloud"
PREVIEW_ID = RELEASE_ID + ".preview"
PREVIEW_TITLE = "OpenXCloud Preview"

def fail(message):
    raise SystemExit(f"make-homebrew.sh: {message}")

def control_field(text, key):
    for line in text.splitlines():
        if line.startswith(key + ":"):
            return line.split(":", 1)[1].strip()
    return None

def compact_changelog_notes(changelog_path, version, preview, max_chars=220):
    try:
        with open(changelog_path, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return ""
    lines = text.splitlines()
    heading = re.compile(r"^## \[Unreleased\](?:\s|$)") if preview else re.compile(
        rf"^## \[{re.escape(version)}\](?:\s|$)"
    )
    start = None
    for idx, line in enumerate(lines):
        if heading.match(line):
            start = idx
            break
    if start is None:
        return ""
    bullets = []
    for line in lines[start + 1:]:
        if line.startswith("## ") or re.match(r"^\[[^\]]+\]:", line):
            break
        stripped = line.lstrip()
        if not (stripped.startswith("- ") or stripped.startswith("* ")):
            continue
        item = stripped[2:].strip()
        item = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", item)
        item = re.sub(r"<[^>]*>", " ", item)
        item = re.sub(r"https?://\S+", "", item, flags=re.IGNORECASE)
        item = item.replace("`", "").replace("\u2014", "-")
        item = re.sub(r"[\x00-\x1f\x7f\x80-\x9f]", "", item)
        item = re.sub(r"\s+", " ", item).strip()
        if not item:
            continue
        bullets.append(f"- {item}")
        if len(bullets) >= 3:
            break
    if not bullets:
        return ""
    notes = "\n".join(bullets)
    if len(notes) > max_chars:
        notes = notes[: max_chars - 3].rstrip() + "..."
    return notes

ipk, out, appinfo_path, base, preview_arg = sys.argv[1:6]
preview = preview_arg == "1"
expected_id = PREVIEW_ID if preview else RELEASE_ID
try:
    with open(appinfo_path) as f:
        info = json.load(f)
except (OSError, ValueError) as exc:
    fail(f"cannot read release appinfo {appinfo_path!r}: {exc}")
if info.get("id") != RELEASE_ID:
    fail(f"release appinfo id {info.get('id')!r} is not {RELEASE_ID!r}")

name = os.path.basename(ipk)
parts = name.split("_")
if len(parts) != 3 or parts[2] != "arm.ipk" or not parts[0] or not parts[1]:
    fail(f"IPK filename must be <app-id>_<version>_arm.ipk (got {name!r})")
filename_id, filename_version = parts[0], parts[1]
if preview:
    match = re.fullmatch(r"([0-9]+(?:\.[0-9]+)*)(?:-[A-Za-z0-9._-]+)?", filename_version)
    if not match:
        fail(f"invalid preview version {filename_version!r} in IPK filename {name!r}; "
             f"webOS requires a numeric version with an optional -<preview suffix>")
    filename_version = match.group(1)
elif not re.fullmatch(r"[0-9]+(?:\.[0-9]+)*", filename_version):
    fail(f"invalid version {filename_version!r} in IPK filename {name!r}; webOS requires a numeric version")

try:
    data = open(ipk, "rb").read()
except OSError as exc:
    fail(f"cannot read IPK {ipk!r}: {exc}")

# Parse the ar archive ourselves (BSD/GNU ar flags differ across hosts): 60-byte headers after magic.
members = {}
pos = 8
try:
    while pos + 60 <= len(data):
        hdr = data[pos:pos + 60]
        if hdr[58:60] != b"`\n":
            break
        mname = hdr[0:16].decode().strip()
        msize = int(hdr[48:58].decode().strip())
        pos += 60
        members[mname] = data[pos:pos + msize]
        pos += msize + (msize % 2)
except (ValueError, UnicodeDecodeError) as exc:
    fail(f"malformed ar archive in IPK {name!r}: {exc}")
if "data.tar.gz" not in members or "control.tar.gz" not in members:
    fail(f"malformed IPK {name!r}: missing data.tar.gz or control.tar.gz")

try:
    with tarfile.open(fileobj=io.BytesIO(members["data.tar.gz"])) as t:
        all_members = t.getmembers()
        installed = sum(m.size for m in all_members if m.isfile())
        appinfos = [
            m for m in all_members
            if m.isfile() and m.name.startswith("usr/palm/applications/") and m.name.endswith("/appinfo.json")
        ]
        packageinfos = [
            m for m in all_members
            if m.isfile() and m.name.startswith("usr/palm/packages/") and m.name.endswith("/packageinfo.json")
        ]
        if len(appinfos) != 1 or len(packageinfos) != 1:
            fail(f"malformed IPK {name!r}: expected one appinfo.json and one packageinfo.json in data.tar.gz")
        appinfo_member, packageinfo_member = appinfos[0], packageinfos[0]
        appinfo_parts = appinfo_member.name.split("/")
        packageinfo_parts = packageinfo_member.name.split("/")
        if len(appinfo_parts) != 5 or len(packageinfo_parts) != 5:
            fail(f"malformed metadata paths in IPK {name!r}: {appinfo_member.name!r}, {packageinfo_member.name!r}")
        appinfo_dir_id, packageinfo_dir_id = appinfo_parts[3], packageinfo_parts[3]
        try:
            ipk_info = json.loads(t.extractfile(appinfo_member).read().decode("utf-8"))
            ipk_package = json.loads(t.extractfile(packageinfo_member).read().decode("utf-8"))
        except (AttributeError, UnicodeDecodeError, ValueError) as exc:
            fail(f"malformed metadata in IPK {name!r}: {exc}")
        if not isinstance(ipk_info, dict) or not isinstance(ipk_package, dict):
            fail(f"malformed metadata in IPK {name!r}: expected JSON objects")
        app_id = ipk_info.get("id")
        version = ipk_info.get("version")
        if preview and ipk_info.get("title") != PREVIEW_TITLE:
            fail(f"preview IPK {name!r} title {ipk_info.get('title')!r} is not {PREVIEW_TITLE!r}")
        if app_id != appinfo_dir_id or ipk_package.get("id") != app_id or ipk_package.get("app") != app_id or \
                ipk_package.get("id") != packageinfo_dir_id:
            fail(
                f"inconsistent app id metadata in IPK {name!r}: "
                f"appinfo dir={appinfo_dir_id!r}, appinfo id={app_id!r}, "
                f"packageinfo dir={packageinfo_dir_id!r}, packageinfo id={ipk_package.get('id')!r}, "
                f"packageinfo app={ipk_package.get('app')!r}"
            )
        if ipk_package.get("version") != version:
            fail(
                f"inconsistent version metadata in IPK {name!r}: "
                f"appinfo={version!r}, packageinfo={ipk_package.get('version')!r}"
            )
except (OSError, EOFError, tarfile.TarError) as exc:
    fail(f"malformed data.tar.gz in IPK {name!r}: {exc}")

try:
    with tarfile.open(fileobj=io.BytesIO(members["control.tar.gz"])) as t:
        control_member = t.extractfile("control")
        if control_member is None:
            raise KeyError("control")
        control_text = control_member.read().decode("utf-8")
except (KeyError, OSError, EOFError, UnicodeDecodeError, tarfile.TarError) as exc:
    fail(f"malformed control.tar.gz in IPK {name!r}: {exc}")
control_id = control_field(control_text, "Package")
control_version = control_field(control_text, "Version")
if control_id != app_id or control_version != version:
    fail(
        f"control metadata mismatch in IPK {name!r}: Package={control_id!r}, Version={control_version!r}, "
        f"appinfo id={app_id!r}, version={version!r}"
    )

ids = {
    "filename": filename_id,
    "appinfo": app_id,
    "packageinfo": packageinfo_dir_id,
    "control": control_id,
}
if preview:
    mismatches = {k: v for k, v in ids.items() if v != PREVIEW_ID}
    if mismatches:
        details = ", ".join(f"{k}={v!r}" for k, v in ids.items())
        fail(f"refusing preview manifest for {name!r}: expected app id {PREVIEW_ID!r}, got ({details})")
else:
    preview_ids = sorted({v for v in ids.values() if isinstance(v, str) and v.endswith(".preview")})
    if preview_ids:
        fail(
            f"refusing preview IPK {name!r}: app id {preview_ids[0]!r} is a preview identity; "
            f"use --preview for the separate preview channel (release id is {RELEASE_ID!r})"
        )
    mismatches = {k: v for k, v in ids.items() if v != RELEASE_ID}
    if mismatches:
        details = ", ".join(f"{k}={v!r}" for k, v in ids.items())
        fail(f"refusing IPK {name!r}: app id mismatch ({details}); release app id is {RELEASE_ID!r}")
if not isinstance(version, str) or not re.fullmatch(r"[0-9]+(?:\.[0-9]+)*", version):
    fail(f"invalid version {version!r} in IPK {name!r}; webOS requires a numeric version")
if version != filename_version:
    fail(f"refusing IPK {name!r}: version mismatch (filename={filename_version!r}, content={version!r})")

allowed_prefixes = (f"usr/palm/applications/{expected_id}/", f"usr/palm/packages/{expected_id}/")
allowed_dirs = {
    "usr",
    "usr/palm",
    "usr/palm/applications",
    "usr/palm/packages",
    f"usr/palm/applications/{expected_id}",
    f"usr/palm/packages/{expected_id}",
}
for member in all_members:
    entry = member.name
    if entry in allowed_dirs or entry.startswith(allowed_prefixes[0]) or entry.startswith(allowed_prefixes[1]):
        continue
    fail(f"unexpected path {entry!r} in IPK {name!r}: content is not under expected app id {expected_id!r}")

if not base:
    if preview:
        base = "https://github.com/batjeciftci/openxcloud/releases/download/preview"
    else:
        base = "https://github.com/batjeciftci/openxcloud/releases/download/v" + version

if preview:
    icon = "https://raw.githubusercontent.com/batjeciftci/openxcloud/main/e2e/preview/icon_large.png"
    title = PREVIEW_TITLE
    description_file = "preview_full_description.html"
else:
    icon = "https://raw.githubusercontent.com/batjeciftci/openxcloud/main/platforms/webos/app/icon_large.png"
    title = info["title"]
    description_file = "full_description.html"
manifest = {
    "id": app_id,
    "version": version,
    "type": info.get("type", "native"),
    "title": title,
    "appDescription": info.get("appDescription", ""),
    "iconUri": icon,
    "sourceUrl": "https://github.com/batjeciftci/openxcloud",
    "ipkUrl": base.rstrip("/") + "/" + name,
    "ipkHash": {"sha256": hashlib.sha256(data).hexdigest()},
    "ipkSize": len(data),
    "installedSize": installed,
    "rootRequired": False,
}
changelog_path = os.path.join(
    os.path.dirname(os.path.abspath(appinfo_path)), "..", "..", "..", "CHANGELOG.md"
)
release_notes = compact_changelog_notes(changelog_path, version, preview)
if release_notes:
    manifest["releaseNotes"] = release_notes
# webosbrew HomebrewRepository schema: packages[] with an inline manifest (or manifestUrl).
repository = {
    "packages": [
        {
            "id": app_id,
            "title": title,
            "shortDescription": info.get("appDescription", ""),
            "fullDescriptionUrl": description_file,
            "iconUri": icon,
            "manifest": manifest,
        }
    ]
}
os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
with open(out, "w") as f:
    json.dump(repository, f, indent=2)
    f.write("\n")
# Single-app manifest for webosbrew/apps-repo (`manifestUrl`); ipkUrl is relative to the
# manifest asset so `<release>/<app>.manifest.json` resolves to the IPK in the same release.
release_manifest = dict(manifest)
release_manifest["ipkUrl"] = name
manifest_path = os.path.join(os.path.dirname(os.path.abspath(out)), app_id + ".manifest.json")
with open(manifest_path, "w") as f:
    json.dump(release_manifest, f, indent=2)
    f.write("\n")
print(out)
print(manifest_path)
PY
