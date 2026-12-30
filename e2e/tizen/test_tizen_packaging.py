#!/usr/bin/env python3
"""Tizen WGT packaging checks: manifest schema, version sync, brand neutrality and web app shell."""
import hashlib
import re
import shutil
import struct
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
TIZEN_APP = REPO / "platforms" / "tizen" / "app"
CONFIG = TIZEN_APP / "config.xml"
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()
BRAND_ICON = REPO / "brand" / "openxcloud-app-icon-512.png"
WEBOS_LOGO = REPO / "platforms" / "webos" / "app" / "logo.png"

WIDGET_NS = "http://www.w3.org/ns/widgets"
TIZEN_NS = "http://tizen.org/ns/widgets"
REQUIRED_PRIVILEGES = {
    "internet",
    "power",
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
    assert profile is not None and profile.attrib.get("name") == "tv-samsung"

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
        item.attrib.get("name", "") for item in root.findall(f"{{{TIZEN_NS}}}privilege")
    }
    missing = REQUIRED_PRIVILEGES - {name.rsplit("/", 1)[-1] for name in privileges}
    assert not missing, f"missing Tizen privileges: {sorted(missing)}"
    # webapis.productinfo.getDuid() only works under Samsung's own privilege URI (the tizen.org one
    # leaves the DUID unavailable on a physical TV).
    assert "http://developer.samsung.com/privilege/productinfo" in privileges
    assert "http://tizen.org/privilege/productinfo" not in privileges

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
    webapis_tag = '<script src="$WEBAPIS/webapis/webapis.js"></script>'
    assert webapis_tag in html, "Samsung Product API script tag required for DUID lookup"
    assert html.find(webapis_tag) < html.find("platform.js"), "Samsung Product API must load before platform.js"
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
        "xcSetVideoAspect",
        "xcSetGamepadExclusive",
        "xcOpenUrl",
        "xcExit",
        "xcGetSamsungTvDuid",
    ):
        assert function in js, f"platform.js missing {function}"
    assert "tizen.power.request" in js and "SCREEN_NORMAL" in js
    assert "tizen.power.release" in js
    for event in ("visibilitychange", "pagehide", "unload"):
        assert event in js, f"platform.js missing {event} keep-awake listener"
    assert "'contain'" in js and "'fill'" in js, "platform.js must honor Fit/Stretch objectFit modes"
    assert "webapis.productinfo.getDuid" in js, "platform.js must read the TV DUID from webapis.productinfo"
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

    version_fn = re.search(r"window\.xcGetTizenVersion\s*=\s*function\s*\(\)\s*\{.*?\n    \};", js, re.S)
    assert version_fn, "xcGetTizenVersion definition not found in platform.js"
    version_body = re.sub(r"^\s*//.*$", "", version_fn.group(0), flags=re.M)
    assert "http://tizen.org/feature/platform.version" in version_body, (
        "xcGetTizenVersion must read Tizen OS version from tizen.systeminfo.getCapability"
    )
    assert "productinfo.getVersion" not in version_body, (
        "xcGetTizenVersion must not call webapis.productinfo.getVersion() (plugin version, not OS version)"
    )


def check_xc_get_tizen_version_runtime():
    node = shutil.which("node")
    if not node:
        return
    platform_js = str(TIZEN_APP / "platform.js")
    script = (
        "const fs = require('fs');\n"
        "const vm = require('vm');\n"
        "const assert = require('assert');\n"
        "const code = fs.readFileSync(process.argv[1], 'utf8');\n"
        "function runCase(opts) {\n"
        "  let getVersionCalls = 0;\n"
        "  const sandbox = {\n"
        "    console,\n"
        "    location: { search: '' },\n"
        "    navigator: { userAgent: '' },\n"
        "    document: { getElementById: () => null, addEventListener: () => {}, hidden: true, visibilityState: 'hidden' },\n"
        "    addEventListener: () => {},\n"
        "    setTimeout,\n"
        "    clearTimeout,\n"
        "    webapis: { productinfo: { getVersion: () => { getVersionCalls++; return '3.0'; }, getDuid: () => '' } },\n"
        "    tizen: opts.hasSystemInfo ? { systeminfo: { getCapability: (k) => k === 'http://tizen.org/feature/platform.version' ? opts.cap : '' } } : undefined,\n"
        "    XC_TIZEN_VERSION: opts.override\n"
        "  };\n"
        "  sandbox.window = sandbox;\n"
        "  vm.runInNewContext(code, sandbox, { filename: 'platform.js' });\n"
        "  return { version: sandbox.xcGetTizenVersion(), getVersionCalls };\n"
        "}\n"
        "const real55 = runCase({ hasSystemInfo: true, cap: '5.5.0', override: '' });\n"
        "assert.strictEqual(real55.version, '5.5.0');\n"
        "assert.strictEqual(real55.getVersionCalls, 0);\n"
        "const fallback = runCase({ hasSystemInfo: false, cap: '', override: '' });\n"
        "assert.strictEqual(fallback.version, '5.5');\n"
        "assert.strictEqual(fallback.getVersionCalls, 0);\n"
        "const overridden = runCase({ hasSystemInfo: true, cap: '5.5.0', override: '6.5' });\n"
        "assert.strictEqual(overridden.version, '6.5');\n"
        "assert.strictEqual(overridden.getVersionCalls, 0);\n"
    )
    res = subprocess.run([node, "-e", script, platform_js], capture_output=True, text=True, timeout=15)
    assert res.returncode == 0, f"xcGetTizenVersion runtime check failed:\n{res.stdout}\n{res.stderr}"


def check_tizen_startup_budget():
    cmake = (REPO / "CMakeLists.txt").read_text(encoding="utf-8")
    flag_blocks = re.findall(
        r'(?:set\(XC_TIZEN_EMCC_FLAGS\s+|string\(APPEND\s+XC_TIZEN_EMCC_FLAGS\s+)"([^"]*)"',
        cmake,
    )
    assert flag_blocks, "XC_TIZEN_EMCC_FLAGS not found in CMakeLists.txt"
    flags = " ".join(flag_blocks)

    def flag_values(name):
        return [
            int(found.group(1))
            for found in re.finditer(rf"-s {name}=(\d+)(?=\s|$)", flags)
        ]

    def flag_value(name):
        values = flag_values(name)
        assert values, f"missing -s {name} in XC_TIZEN_EMCC_FLAGS"
        return values

    assert "-s ALLOW_MEMORY_GROWTH=1" in flags, "Tizen build must keep memory growth enabled"
    pools = flag_value("PTHREAD_POOL_SIZE")
    totals = flag_value("TOTAL_MEMORY")
    maxes = flag_value("WASM_MEM_MAX")
    stacks = flag_value("DEFAULT_PTHREAD_STACK_SIZE")
    for pool in pools:
        assert 1 <= pool <= 8, f"Tizen PTHREAD_POOL_SIZE={pool} must stay bounded to at most 8 boot Workers"
    for total_memory in totals:
        assert total_memory <= 64 * 1024 * 1024, (
            f"Tizen TOTAL_MEMORY={total_memory} exceeds the 64 MiB startup memory budget"
        )
    for wasm_mem_max in maxes:
        assert wasm_mem_max <= 256 * 1024 * 1024, (
            f"Tizen WASM_MEM_MAX={wasm_mem_max} exceeds the 256 MiB growth cap"
        )
    assert max(totals) <= min(maxes), "TOTAL_MEMORY must not exceed WASM_MEM_MAX"
    for stack in stacks:
        assert stack == 524288, f"Tizen DEFAULT_PTHREAD_STACK_SIZE={stack} must stay 524288"

    artwork = (REPO / "packages" / "ui" / "src" / "artwork.cpp").read_text(encoding="utf-8")
    worker = re.search(
        r"#if defined\(__EMSCRIPTEN__\)(?:\s*(?://[^\n]*))*\s+constexpr int kWorkerCount = (\d+);",
        artwork,
    )
    assert worker and int(worker.group(1)) == 1, "Tizen ArtService must keep one artwork worker"


def check_tizen_emscripten_fixes():
    tizen = REPO / "platforms" / "tizen"
    cxx_suffixes = {".c", ".cc", ".cpp", ".h", ".hh", ".hpp"}
    offenders = []
    for path in sorted(tizen.rglob("*")):
        if path.is_file() and path.suffix in cxx_suffixes:
            if re.search(r"\bthread_local\b", path.read_text(encoding="utf-8")):
                offenders.append(str(path.relative_to(REPO)))
    assert not offenders, f"Tizen C++ must not use thread_local (collapsed by fastcomp): {offenders}"

    window_cpp = (tizen / "adapters" / "tizen_window.cpp").read_text(encoding="utf-8")
    assert "SDL_HINT_VIDEO_ALLOW_SCREENSAVER" in window_cpp
    assert "SDL_DisableScreenSaver()" in window_cpp

    patches = tizen / "patches"
    ldc = (patches / "libdatachannel-emscripten-1.39.4.7.patch").read_text(encoding="utf-8")
    assert "src/impl/utils.cpp" in ldc and "src/impl/utils.hpp" in ldc
    assert "__EMSCRIPTEN__" in ldc and "random_engine()" in ldc
    assert "locked_random_engine_wrapper" in ldc and "std::mutex" in ldc

    juice = (patches / "libjuice-emscripten-1.39.4.7.patch").read_text(encoding="utf-8")
    assert "SOCK_DGRAM | SOCK_NONBLOCK" in juice
    assert "SOCK_STREAM | SOCK_NONBLOCK" in juice
    assert "interrupt_sock" in juice and "127.0.0.1" in juice
    assert "conn_poll_interrupt" in juice
    assert "udp_recvfrom(interrupt_pfd->fd, &dummy, 1, &src) > 0" in juice
    assert "udp_get_addrs" in juice and "#elif defined(__EMSCRIPTEN__)" in juice
    assert "192.0.2.1" in juice and "2001:db8::1" in juice
    assert juice.count("!addr_is_any((const struct sockaddr *)&probe.addr)") == 2

    sctp = (patches / "usrsctp-emscripten-1.39.4.7.patch").read_text(encoding="utf-8")
    assert "sctp_userspace_get_mtu_from_ifn" in sctp
    assert "__EMSCRIPTEN__" in sctp and "return 1280;" in sctp

    common_patches = REPO / "ci" / "patches"
    common_ldc = (common_patches / "libdatachannel-openxcloud-transport.patch").read_text(encoding="utf-8")
    assert "\u2014" not in common_ldc
    assert "iceRtt()" in common_ldc and "message->dscp = 0" in common_ldc
    common_juice = (common_patches / "libjuice-openxcloud-stun-rtt-buffers.patch").read_text(encoding="utf-8")
    assert "\u2014" not in common_juice
    assert "juice_get_rtt_ms" in common_juice and "2 * 1024 * 1024" in common_juice
    assert "dlsym(RTLD_DEFAULT, \"getifaddrs\")" in common_juice

    cmake = (REPO / "CMakeLists.txt").read_text(encoding="utf-8")
    ldc_blocks = re.findall(
        r"set_target_properties\(LibDataChannel::LibDataChannel PROPERTIES(.*?)\)",
        cmake,
        re.DOTALL,
    )
    tizen_blocks = [b for b in ldc_blocks if "install-tizen" in b]
    assert len(tizen_blocks) == 1, f"expected 1 Tizen LibDataChannel block, got {len(tizen_blocks)}"
    tizen_props = tizen_blocks[0]
    assert "${TP}/install-tizen/include" in tizen_props, tizen_props
    assert "${TP}/libdatachannel/include" not in tizen_props, (
        "Tizen LibDataChannel must resolve rtc/ headers from install-tizen/include, not unpatched third_party/libdatachannel/include"
    )


def check_tizen_no_i64_atomic_gate():
    script = (REPO / "release" / "scripts" / "build-tizen.sh").read_text(encoding="utf-8")
    assert "wasm-dis" in script, "build-tizen.sh must disassemble xcloud-tizen.wasm with wasm-dis"
    assert r"i64\.atomic" in script, "build-tizen.sh must check for i64.atomic opcodes"
    build_pos = script.find('cmake --build "$build" --target xcloud-tizen')
    gate_marker = 'Checking xcloud-tizen.wasm for forbidden i64.atomic opcodes'
    gate_pos = script.find(gate_marker)
    stage_pos = script.find('== Staging web app')
    assert 0 <= build_pos < gate_pos < stage_pos, (
        "i64.atomic wasm gate must run right after building xcloud-tizen and before staging"
    )
    gate_section = script[gate_pos:stage_pos]
    assert r"i64\.atomic" in gate_section, "final gate must scan disassembled wasm for i64.atomic"
    assert "exit 1" in gate_section, "build-tizen.sh must fail non-zero when i64.atomic opcodes exist"


def main():
    check_config()
    check_index_html()
    check_platform_js()
    check_xc_get_tizen_version_runtime()
    check_tizen_startup_budget()
    check_tizen_emscripten_fixes()
    check_tizen_no_i64_atomic_gate()
    print("tizen packaging checks passed")


if __name__ == "__main__":
    main()
