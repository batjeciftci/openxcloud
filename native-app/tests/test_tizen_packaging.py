#!/usr/bin/env python3
"""Tizen WGT packaging checks: manifest schema, version sync, brand neutrality and web app shell."""
import hashlib
import re
import struct
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
NATIVE_APP = HERE.parent
REPO = NATIVE_APP.parent
TIZEN_APP = NATIVE_APP / "tizen" / "app"
CONFIG = TIZEN_APP / "config.xml"
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()
BRAND_ICON = REPO / "brand" / "openxcloud-app-icon-512.png"
WEBOS_LOGO = NATIVE_APP / "webos" / "app" / "logo.png"

WIDGET_NS = "http://www.w3.org/ns/widgets"
TIZEN_NS = "http://tizen.org/ns/widgets"
REQUIRED_PRIVILEGES = {
    "internet",
    "tv.inputdevice",
    "tv.audio",
    "fullscreen",
    "application.launch",
    "productinfo",
    "filesystem.read",
    "filesystem.write",
    "unlimitedstorage",
    "mediastorage",
}
OPTIONAL_TIZEN_KEYS = {
    "ColorF0Red",
    "ColorF1Green",
    "ColorF2Yellow",
    "ColorF3Blue",
    "MediaPlayPause",
    "MediaPlay",
    "MediaPause",
    "MediaStop",
    "Info",
}
MANDATORY_TIZEN_KEYS = {"Return", "Exit", "Up", "Down", "Left", "Right", "Enter"}
TIZEN_PACKAGE_ID = "OpenXCloud"
TIZEN_APP_ID = "OpenXCloud.OpenXCloud"
FORBIDDEN_BRANDING = ("xbox", "microsoft", "samsung", "lg", "webos", "tizen")


def png_size(path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"{path} is not a PNG"
    width, height = struct.unpack(">II", data[16:24])
    return width, height


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_config():
    root = ET.parse(CONFIG).getroot()
    assert root.tag == f"{{{WIDGET_NS}}}widget"
    assert root.attrib.get("version") == VERSION, f"config.xml version must match VERSION ({VERSION})"
    assert root.attrib.get("id") == "http://github.com/batjeciftci/openxcloud"

    app = root.find(f"{{{TIZEN_NS}}}application")
    assert app is not None, "tizen:application is required"
    assert app.attrib.get("required_version") == "5.5"
    package_id = app.attrib.get("package", "")
    app_id = app.attrib.get("id", "")
    assert re.fullmatch(r"[A-Za-z0-9]{10}", package_id), "Tizen package ID must be 10 alphanumeric characters"
    assert package_id == TIZEN_PACKAGE_ID
    assert app_id == TIZEN_APP_ID
    assert app_id.startswith(package_id + ".") and re.fullmatch(r"[A-Za-z0-9]+\.[A-Za-z0-9]+", app_id)

    profile = root.find(f"{{{TIZEN_NS}}}profile")
    assert profile is not None and profile.attrib.get("name") == "tizen"

    access = root.find(f"{{{WIDGET_NS}}}access")
    assert access is not None and access.attrib.get("origin") == "*" and access.attrib.get("subdomains") == "true", (
        "config.xml must declare <access origin=\"*\" subdomains=\"true\"/>"
    )

    name = root.find(f"{{{WIDGET_NS}}}name")
    assert name is not None and name.text == "OpenXCloud"
    description = root.find(f"{{{WIDGET_NS}}}description")
    assert description is not None and description.text == "OpenXCloud"

    metadata = {}
    for item in root.findall(f"{{{TIZEN_NS}}}metadata"):
        metadata[item.attrib.get("key", "")] = item.attrib.get("value", "")
    assert metadata.get("http://samsung.com/tv/metadata/use.game.mode") == "true"

    privileges = {
        item.attrib.get("name", "").rsplit("/", 1)[-1]
        for item in root.findall(f"{{{TIZEN_NS}}}privilege")
    }
    missing = REQUIRED_PRIVILEGES - privileges
    assert not missing, f"missing Tizen privileges: {sorted(missing)}"

    icon = root.find(f"{{{WIDGET_NS}}}icon")
    assert icon is not None and icon.attrib.get("src") == "icon.png"
    content = root.find(f"{{{WIDGET_NS}}}content")
    assert content is not None and content.attrib.get("src") == "index.html"

    icon_path = TIZEN_APP / "icon.png"
    assert icon_path.is_file()
    assert png_size(icon_path) == (512, 512), "Tizen icon must be 512x512"
    assert sha256(icon_path) == sha256(BRAND_ICON), "Tizen icon must come from the shared brand master"
    logo_path = TIZEN_APP / "logo.png"
    assert logo_path.is_file()
    assert png_size(logo_path) == (256, 256)
    assert sha256(logo_path) == sha256(WEBOS_LOGO), "Tizen logo must reuse the shared brand mark"

    for label, text in (("name", name.text or ""), ("description", description.text or "")):
        lowered = text.lower()
        for brand in FORBIDDEN_BRANDING:
            assert brand not in lowered, f"{label} contains forbidden brand term {brand!r}"


def check_index_html():
    html = (TIZEN_APP / "index.html").read_text(encoding="utf-8")
    lower = html.lower()
    title = re.search(r"<title>(.*?)</title>", lower, re.S)
    assert title and title.group(1).strip() == "openxcloud"
    video_pos = lower.find('<video id="xc-video"')
    canvas_pos = lower.find('<canvas id="canvas"')
    assert video_pos >= 0 and canvas_pos >= 0, "video and canvas elements are required"
    assert video_pos < canvas_pos, "video must sit behind the canvas"
    assert 'width="1920"' in lower and 'height="1080"' in lower
    assert "background: transparent" in lower
    assert "xcloud-tizen.js" in html and "platform.js" in html
    assert html.find("platform.js") < html.find("xcloud-tizen.js"), "platform.js must load before the module"
    assert "http://" not in html and "https://" not in html, "no external URLs in index.html"
    assert 'src="xcloud-tizen.js"' in html
    # The document title is the visible brand surface; bundle filenames stay platform-specific.
    for brand in FORBIDDEN_BRANDING:
        assert brand not in title.group(1), f"index title contains forbidden brand term {brand!r}"


def check_platform_js():
    js = (TIZEN_APP / "platform.js").read_text(encoding="utf-8")
    assert "\u2014" not in js
    for function in (
        "xcRegisterTizenKeys",
        "xcGetTizenVersion",
        "xcSetVideoRect",
        "xcSetGamepadExclusive",
        "xcOpenUrl",
        "xcExit",
    ):
        assert function in js, f"platform.js missing {function}"
    assert "registerKeyBatch" in js
    assert "registerKey(" in js, "platform.js needs a per-key registration fallback"
    assert "tvinputdevice" in js
    assert "xc-video" in js and "canvas" in js
    assert "10009" in js and "10182" in js and "10252" in js
    assert "webapis.productinfo" in js
    assert "Module.canvas" in js, "platform.js must bind Module.canvas before Emscripten starts"
    assert "xc_debug=1" in js
    assert "xcEnableDiag" not in js and "__xcDiag" not in js, "release page must not expose debug hooks"

    optional_match = re.search(r"var\s+tizenOptionalKeys\s*=\s*\[(.*?)\];", js, re.S)
    assert optional_match, "optional Tizen key list not found"
    optional_keys = set(re.findall(r"['\"]([A-Za-z0-9]+)['\"]", optional_match.group(1)))
    assert optional_keys == OPTIONAL_TIZEN_KEYS, f"optional Tizen keys mismatch: {sorted(optional_keys)}"
    assert not (optional_keys & MANDATORY_TIZEN_KEYS), "mandatory Tizen keys must not be registered"
    assert not re.search(r"registerKeyBatch\s*\(\s*\[[^\]]*['\"](Return|Exit|Up|Down|Left|Right|Enter)['\"]", js), (
        "mandatory Tizen keys must not appear in registerKeyBatch"
    )


def main():
    check_config()
    check_index_html()
    check_platform_js()
    print("tizen packaging checks passed")


if __name__ == "__main__":
    main()
