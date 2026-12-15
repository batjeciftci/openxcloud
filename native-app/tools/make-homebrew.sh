#!/bin/bash
# Write a webosbrew Homebrew repo manifest (apps.json) for a built .ipk.
# Usage: tools/make-homebrew.sh <ipk> <out.json> [ipk-url-base]
# ipkUrl is a placeholder host until the IPK is published; replace it (or pass a URL base such as
# https://example.org/releases) before serving the repo to Homebrew.
set -euo pipefail

ipk=$1
out=$2
base=${3:-https://github.com/batjeciftci/openxcloud/releases/download/v1.0.0}
here=$(cd "$(dirname "$0")/.." && pwd)

python3 - "$ipk" "$out" "$here/webos/app/appinfo.json" "$base" <<'PY'
import hashlib, io, json, os, sys, tarfile

ipk, out, appinfo_path, base = sys.argv[1:5]
info = json.load(open(appinfo_path))
name = os.path.basename(ipk)
app_id, version = name.split("_")[0], name.split("_")[1]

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

manifest = {
    "id": app_id,
    "version": version,
    "type": info.get("type", "native"),
    "title": info["title"],
    "appDescription": info.get("appDescription", ""),
    "iconUri": "",
    "sourceUrl": "",
    "ipkUrl": base.rstrip("/") + "/" + name,
    "ipkHash": {"sha256": hashlib.sha256(data).hexdigest()},
    "ipkSize": len(data),
    "installedSize": installed,
    "rootRequired": False,
}
os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
with open(out, "w") as f:
    json.dump([manifest], f, indent=2)
    f.write("\n")
print(out)
PY
