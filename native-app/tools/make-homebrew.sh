#!/bin/bash
# Write a webosbrew Homebrew repo manifest (apps.json) for a built .ipk.
# Usage: tools/make-homebrew.sh <ipk> <out.json> [ipk-url-base]
# ipkUrl defaults to the GitHub release asset URL for the version in the IPK filename;
# pass a URL base to override it (e.g. https://example.org/releases).
set -euo pipefail

ipk=$1
out=$2
base=${3:-}
here=$(cd "$(dirname "$0")/.." && pwd)

python3 - "$ipk" "$out" "$here/webos/app/appinfo.json" "$base" <<'PY'
import hashlib, io, json, os, sys, tarfile

ipk, out, appinfo_path, base = sys.argv[1:5]
info = json.load(open(appinfo_path))
name = os.path.basename(ipk)
app_id, version = name.split("_")[0], name.split("_")[1]
if not base:
    base = "https://github.com/batjeciftci/openxcloud/releases/download/v" + version

data = open(ipk, "rb").read()
# Parse the ar archive ourselves (BSD/GNU ar flags differ across hosts): 60-byte headers after magic.
members = {}
pos = 8
while pos + 60 <= len(data):
    hdr = data[pos:pos + 60]
    if hdr[58:60] != b"`\n":
        break
    mname = hdr[0:16].decode().strip()
    msize = int(hdr[48:58].decode().strip())
    pos += 60
    members[mname] = data[pos:pos + msize]
    pos += msize + (msize % 2)
with tarfile.open(fileobj=io.BytesIO(members["data.tar.gz"])) as t:
    installed = sum(m.size for m in t.getmembers() if m.isfile())

icon = "https://raw.githubusercontent.com/batjeciftci/openxcloud/main/native-app/webos/app/icon_large.png"
manifest = {
    "id": app_id,
    "version": version,
    "type": info.get("type", "native"),
    "title": info["title"],
    "appDescription": info.get("appDescription", ""),
    "iconUri": icon,
    "sourceUrl": "https://github.com/batjeciftci/openxcloud",
    "ipkUrl": base.rstrip("/") + "/" + name,
    "ipkHash": {"sha256": hashlib.sha256(data).hexdigest()},
    "ipkSize": len(data),
    "installedSize": installed,
    "rootRequired": False,
}
# webosbrew HomebrewRepository schema: packages[] with an inline manifest (or manifestUrl).
repository = {
    "packages": [
        {
            "id": app_id,
            "title": info["title"],
            "shortDescription": info.get("appDescription", ""),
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
