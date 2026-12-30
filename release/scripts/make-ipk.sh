#!/bin/bash
# Build a webOS .ipk from a staged app directory (one containing appinfo.json).
# Usage: release/scripts/make-ipk.sh <staged-app-dir> <output-dir>
# An .ipk is an ar archive of: debian-binary, control.tar.gz, data.tar.gz
# (the same layout ares-package produces). Uses Python's tarfile/gzip/ar writer so it works on
# macOS and Linux and never emits GNU ar member-name slashes that the TV's BusyBox ar rejects.
set -euo pipefail

src=$(realpath "$1")
mkdir -p "$2"
out=$(realpath "$2")
[[ -f "$src/appinfo.json" ]] || { echo "No appinfo.json in $src" >&2; exit 1; }
command -v python3 >/dev/null || { echo "python3 is required" >&2; exit 1; }

python3 - "$src" "$out" <<'PY'
import gzip, io, json, os, stat, sys, tarfile, time

src, out = sys.argv[1], sys.argv[2]
# Real timestamps are required: TVs and webosbrew-ipk-verify reject packages whose files are all
# dated 1970-01-01. Set SOURCE_DATE_EPOCH for a reproducible build.
build_time = int(os.environ.get("SOURCE_DATE_EPOCH", time.time()))
info = json.load(open(os.path.join(src, "appinfo.json")))
app_id = info["id"]
version = info["version"]
vendor = info["vendor"]
title = info["title"]

def clean_tarinfo(ti):
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "root"
    ti.mtime = build_time
    return ti

def write_tar_gz(add_fn):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.GNU_FORMAT) as t:
        add_fn(t)
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=build_time, compresslevel=9) as gz:
        gz.write(raw.getvalue())
    return buf.getvalue()

# data.tar.gz
data_members = []
total_bytes = 0
for root, dirs, files in os.walk(src):
    dirs.sort()
    files.sort()
    for d in dirs:
        full = os.path.join(root, d)
        rel = os.path.relpath(full, src).replace(os.sep, "/")
        data_members.append(("usr/palm/applications/" + app_id + "/" + rel, full, "dir"))
    for f in files:
        full = os.path.join(root, f)
        rel = os.path.relpath(full, src).replace(os.sep, "/")
        data_members.append(("usr/palm/applications/" + app_id + "/" + rel, full, "file"))
        total_bytes += os.path.getsize(full)
data_members.sort(key=lambda m: m[0])

package_info = {
    "app": app_id,
    "id": app_id,
    "loc_name": title,
    "package_format_version": 2,
    "vendor": vendor,
    "version": version,
}
package_info_bytes = (json.dumps(package_info, indent=4) + "\n").encode()
total_bytes += len(package_info_bytes)

def add_data(t):
    seen_dirs = set()
    def ensure_dir(path, uid=0, gid=0, mode=0o755):
        if not path or path in seen_dirs:
            return
        parts = path.split("/")
        for i in range(1, len(parts) + 1):
            p = "/".join(parts[:i])
            if p in seen_dirs:
                continue
            ti = tarfile.TarInfo(p)
            ti.type = tarfile.DIRTYPE
            ti.mode = mode if p == path else 0o755
            ti.uid, ti.gid = uid, gid
            ti.uname, ti.gname = "root", "root"
            ti.mtime = build_time
            t.addfile(ti)
            seen_dirs.add(p)
    for arc, full, kind in data_members:
        if kind == "dir":
            # Preserve directory permissions; conf/ is created below with root:5000 1770.
            if arc.rsplit("/", 1)[-1] == "conf":
                continue
            ensure_dir(arc)
            ti = t.getmember(arc)
            ti.mode = (stat.S_IMODE(os.stat(full).st_mode) or 0o755) | 0o700
        else:
            parent = arc.rsplit("/", 1)[0]
            ensure_dir(parent)
            ti = tarfile.TarInfo(arc)
            ti.size = os.path.getsize(full)
            ti.mode = stat.S_IMODE(os.stat(full).st_mode) & 0o777 or 0o644
            ti.mtime = build_time
            ti.uid, ti.gid = 0, 0
            ti.uname, ti.gname = "root", "root"
            with open(full, "rb") as fh:
                t.addfile(ti, fh)
    # Package metadata
    ensure_dir("usr/palm/packages/" + app_id)
    ti = tarfile.TarInfo("usr/palm/packages/" + app_id + "/packageinfo.json")
    ti.size = len(package_info_bytes)
    ti.mode = 0o644
    ti.mtime = build_time
    ti.uid, ti.gid = 0, 0
    ti.uname, ti.gname = "root", "root"
    t.addfile(ti, io.BytesIO(package_info_bytes))
    # conf/ is writable by the app's jail group: ship root:5000 mode 1770 (as xbStreamTV/moonlight).
    # webOS 3.x opkg (libbb get_header_tar/update_gnamecache) resolves the group by name and
    # extracts an empty gname as gid 0, so ship the numeric group name "5000".
    conf = "usr/palm/applications/" + app_id + "/conf"
    ensure_dir("usr/palm/applications/" + app_id)
    ti = tarfile.TarInfo(conf)
    ti.type = tarfile.DIRTYPE
    ti.mode = 0o1770
    ti.uid, ti.gid = 0, 5000
    ti.uname, ti.gname = "root", "5000"
    ti.mtime = build_time
    t.addfile(ti)
data_tar_gz = write_tar_gz(add_data)

# control.tar.gz
size_kb = max(1, (total_bytes + 1023) // 1024)
control = f"""Package: {app_id}
Version: {version}
Section: misc
Priority: optional
Architecture: arm
Installed-Size: {size_kb}
Maintainer: {vendor}
Description: {title}
webOS-Package-Format-Version: 2
webOS-Packager-Version: x.y.x
""".encode()

def add_control(t):
    ti = tarfile.TarInfo("control")
    ti.size = len(control)
    ti.mode = 0o644
    ti.mtime = build_time
    ti.uid, ti.gid = 0, 0
    ti.uname, ti.gname = "root", "root"
    t.addfile(ti, io.BytesIO(control))

control_tar_gz = write_tar_gz(add_control)
debian_binary = b"2.0\n"

# ar archive with plain member names (BusyBox ar rejects GNU ar's trailing "/").
def ar_header(name, size):
    hdr = f"{name:<16}{build_time:<12}{0:<6}{0:<6}{'100644':<8}{size:<10}`\n".encode()
    assert len(hdr) == 60
    return hdr

ipk = os.path.join(out, f"{app_id}_{version}_arm.ipk")
with open(ipk, "wb") as f:
    f.write(b"!<arch>\n")
    for name, payload in (("debian-binary", debian_binary), ("control.tar.gz", control_tar_gz),
                          ("data.tar.gz", data_tar_gz)):
        f.write(ar_header(name, len(payload)))
        f.write(payload)
        if len(payload) % 2:
            f.write(b"\n")
print(ipk)
PY
