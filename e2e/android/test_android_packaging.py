#!/usr/bin/env python3
"""Android & Android TV packaging checks: manifest, minSdk 21, Leanback banner, brand neutrality and APK layout."""
import re
import shutil
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
ANDROID_APP = REPO / "platforms" / "android" / "app" / "src" / "main"
ANDROID_PATCH = REPO / "platforms" / "android" / "patches" / "sdl2-android-java.patch"
FETCH_DEPS = REPO / "ci" / "scripts" / "fetch-deps.sh"
MANIFEST = ANDROID_APP / "AndroidManifest.xml"
ACTIVITY = ANDROID_APP / "java" / "io" / "github" / "batjeciftci" / "openxcloud" / "OpenXCloudActivity.java"
KEEP_ALIVE_SERVICE = (
    ANDROID_APP / "java" / "io" / "github" / "batjeciftci" / "openxcloud" / "StreamKeepAliveService.java"
)
VIDEO_FSR_RENDERER = (
    ANDROID_APP / "java" / "io" / "github" / "batjeciftci" / "openxcloud" / "VideoFsrRenderer.java"
)
STRINGS = ANDROID_APP / "res" / "values" / "strings.xml"
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()

ANDROID_NS = "{http://schemas.android.com/apk/res/android}"
FORBIDDEN_BRANDING = ("xbox", "microsoft", "samsung", "lg", "webos", "tizen", "sony", "nvidia")
EXPECTED_ABIS = ("armeabi-v7a", "arm64-v8a", "x86_64")
EXPECTED_SOS = ("libc++_shared.so", "libSDL2.so", "libmain.so")


def png_size(path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"{path} is not a PNG"
    return struct.unpack(">II", data[16:24])


def check_manifest():
    root = ET.parse(MANIFEST).getroot()
    assert root.tag == "manifest"
    assert root.attrib.get("package") == "io.github.batjeciftci.openxcloud"
    assert root.attrib.get(f"{ANDROID_NS}versionName") == VERSION

    uses_sdk = root.find("uses-sdk")
    assert uses_sdk is not None
    assert uses_sdk.attrib.get(f"{ANDROID_NS}minSdkVersion") == "21"
    target_sdk = int(uses_sdk.attrib.get(f"{ANDROID_NS}targetSdkVersion", "0"))
    assert target_sdk >= 35, f"expected targetSdk >= 35, got {target_sdk}"

    perms = {el.attrib.get(f"{ANDROID_NS}name") for el in root.findall("uses-permission")}
    for required in (
        "android.permission.INTERNET",
        "android.permission.ACCESS_NETWORK_STATE",
        "android.permission.CHANGE_WIFI_MULTICAST_STATE",
        "android.permission.VIBRATE",
        "android.permission.WAKE_LOCK",
        "android.permission.FOREGROUND_SERVICE",
        "android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK",
    ):
        assert required in perms, f"missing permission {required}"

    features = {
        el.attrib.get(f"{ANDROID_NS}name"): el.attrib.get(f"{ANDROID_NS}required")
        for el in root.findall("uses-feature")
        if el.attrib.get(f"{ANDROID_NS}name")
    }
    for optional in (
        "android.software.leanback",
        "android.hardware.touchscreen",
        "android.hardware.gamepad",
        "android.hardware.type.automotive",
    ):
        assert features.get(optional) == "false", f"{optional} must have android:required=\"false\""

    app = root.find("application")
    assert app is not None
    assert app.attrib.get(f"{ANDROID_NS}allowBackup") == "false", "allowBackup must be false"
    assert app.attrib.get(f"{ANDROID_NS}debuggable") == "false", "source manifest must keep debuggable=false"
    assert app.attrib.get(f"{ANDROID_NS}appCategory") == "game", "application must declare appCategory=game"
    assert app.attrib.get(f"{ANDROID_NS}banner") == "@drawable/tv_banner"
    assert app.attrib.get(f"{ANDROID_NS}icon") == "@mipmap/ic_launcher"

    app_meta = {
        el.attrib.get(f"{ANDROID_NS}name"): el.attrib
        for el in app.findall("meta-data")
        if el.attrib.get(f"{ANDROID_NS}name")
    }
    assert "com.android.automotive" in app_meta, "missing com.android.automotive application meta-data"
    assert app_meta["com.android.automotive"].get(f"{ANDROID_NS}resource") == "@xml/automotive_app_desc", (
        "com.android.automotive must reference @xml/automotive_app_desc"
    )

    act = app.find("activity")
    assert act is not None
    assert act.attrib.get(f"{ANDROID_NS}name") == ".OpenXCloudActivity"
    assert act.attrib.get(f"{ANDROID_NS}exported") == "true"
    assert act.attrib.get(f"{ANDROID_NS}screenOrientation") == "unspecified"
    act_meta = {
        el.attrib.get(f"{ANDROID_NS}name"): el.attrib.get(f"{ANDROID_NS}value")
        for el in act.findall("meta-data")
        if el.attrib.get(f"{ANDROID_NS}name")
    }
    assert act_meta.get("distractionOptimized") == "false", (
        "OpenXCloudActivity must explicitly declare distractionOptimized=false (never true)"
    )
    config_changes = set((act.attrib.get(f"{ANDROID_NS}configChanges") or "").split("|"))
    for change in (
        "density",
        "fontScale",
        "touchscreen",
        "orientation",
        "screenSize",
        "uiMode",
        "colorMode",
        "layoutDirection",
        "locale",
    ):
        assert change in config_changes, f"missing configChanges entry {change}"

    categories = set()
    actions = set()
    for flt in act.findall("intent-filter"):
        for a in flt.findall("action"):
            actions.add(a.attrib.get(f"{ANDROID_NS}name"))
        for c in flt.findall("category"):
            categories.add(c.attrib.get(f"{ANDROID_NS}name"))
    assert "android.intent.action.MAIN" in actions
    assert "android.intent.category.LAUNCHER" in categories
    assert "android.intent.category.LEANBACK_LAUNCHER" in categories

    services = {
        el.attrib.get(f"{ANDROID_NS}name"): el.attrib
        for el in app.findall("service")
        if el.attrib.get(f"{ANDROID_NS}name")
    }
    assert ".StreamKeepAliveService" in services, "missing .StreamKeepAliveService declaration"
    keep_alive_svc = services[".StreamKeepAliveService"]
    assert keep_alive_svc.get(f"{ANDROID_NS}exported") == "false", (
        "StreamKeepAliveService must declare android:exported=\"false\""
    )
    assert keep_alive_svc.get(f"{ANDROID_NS}foregroundServiceType") == "mediaPlayback", (
        "StreamKeepAliveService must declare android:foregroundServiceType=\"mediaPlayback\""
    )


def check_resources_and_activity():
    strings_root = ET.parse(STRINGS).getroot()
    names = {el.attrib.get("name"): (el.text or "") for el in strings_root.findall("string")}
    assert names.get("app_name") == "OpenXCloud"
    assert names.get("stream_keep_alive_text"), "missing stream_keep_alive_text string"
    for str_name, str_val in names.items():
        for brand in FORBIDDEN_BRANDING:
            assert brand not in str_val.lower(), f"forbidden branding {brand!r} in string {str_name}"

    res = ANDROID_APP / "res"
    expected_icons = {
        "mipmap-mdpi/ic_launcher.png": (48, 48),
        "mipmap-hdpi/ic_launcher.png": (72, 72),
        "mipmap-xhdpi/ic_launcher.png": (96, 96),
        "mipmap-xxhdpi/ic_launcher.png": (144, 144),
        "mipmap-xxxhdpi/ic_launcher.png": (192, 192),
    }
    for rel, dims in expected_icons.items():
        path = res / rel
        assert path.is_file(), f"missing launcher icon {path}"
        assert png_size(path) == dims, f"{rel} expected {dims}, got {png_size(path)}"

    assert (res / "mipmap-anydpi-v26" / "ic_launcher.xml").is_file()
    assert (res / "drawable" / "ic_launcher_background.xml").is_file()
    assert (res / "drawable" / "ic_launcher_foreground.xml").is_file()
    stat_icon = res / "drawable" / "ic_stat_openxcloud.xml"
    assert stat_icon.is_file(), "missing transparent monochrome notification icon ic_stat_openxcloud.xml"
    stat_xml = stat_icon.read_text(encoding="utf-8")
    assert 'android:fillColor="#FFFFFFFF"' in stat_xml, "ic_stat_openxcloud.xml must use solid white monochrome fill"
    assert "#FF000000" not in stat_xml, "ic_stat_openxcloud.xml must keep a transparent background"

    auto_desc = res / "xml" / "automotive_app_desc.xml"
    assert auto_desc.is_file(), "missing AAOS parked-app descriptor res/xml/automotive_app_desc.xml"
    auto_root = ET.parse(auto_desc).getroot()
    assert auto_root.tag == "automotiveApp", f"expected <automotiveApp>, got <{auto_root.tag}>"
    auto_uses = {el.attrib.get("name") for el in auto_root.findall("uses")}
    assert "media" not in auto_uses and "template" not in auto_uses, (
        f"parked AAOS app must not declare driving-mode uses: {auto_uses!r}"
    )

    banner = res / "drawable-xhdpi" / "tv_banner.png"
    assert banner.is_file(), "missing Android TV Leanback banner"
    assert png_size(banner) == (320, 180), f"tv_banner.png must be 320x180, got {png_size(banner)}"

    logo = ANDROID_APP / "assets" / "logo.png"
    assert logo.is_file(), "missing bundled assets/logo.png"
    assert png_size(logo) == (256, 256)

    java = ACTIVITY.read_text(encoding="utf-8")
    assert "\u2014" not in java, "em dash forbidden"
    assert "BuildConfig.DEBUG" in java, "debug diagnostics must be gated on BuildConfig.DEBUG"
    assert "xc_debug" in java
    assert "ca-certificates.crt" in java
    assert "fonts/DejaVuSans.ttf" in java
    assert "fonts/DejaVuSans-Bold.ttf" in java
    assert "logo.png" in java
    assert '"c++_shared"' in java and '"SDL2"' in java and '"main"' in java
    assert "Api30InsetsHelper" in java, "API 30 WindowInsetsController must be isolated"
    assert "SYSTEM_UI_FLAG_IMMERSIVE_STICKY" in java
    assert "onWindowFocusChanged" in java
    assert "setOrientationBis(" in java, "TV orientation no-op override required"
    assert 'FEATURE_AUTOMOTIVE = "android.hardware.type.automotive"' in java, (
        "AAOS feature string literal required for minSdk 21 compatibility"
    )
    assert "PackageManager.FEATURE_AUTOMOTIVE" not in java, (
        "must not reference API 23 PackageManager.FEATURE_AUTOMOTIVE constant directly"
    )
    assert "public boolean isAutomotiveDevice()" in java, "isAutomotiveDevice() required"
    assert "public static boolean isAutomotive()" in java, "isAutomotive() static JNI helper required"
    assert "if (isTv() || isAutomotive()) return;" in java, "AAOS must never lock orientation"
    assert "setVideoVisible(" in java, "deferred video surface visibility helper required"
    assert "View.GONE" in java, "video SurfaceView must start GONE during boot"
    assert "reportStartupFailure(" in java, "startup failure diagnostic dialog required"
    assert "setStreamingWifiLock(" in java, "streaming WifiLock JNI bridge required"
    assert "WIFI_MODE_FULL_LOW_LATENCY" in java, "API 29+ low-latency WifiLock required"
    assert "WIFI_MODE_FULL_HIGH_PERF" in java, "API 21-28 high-perf WifiLock fallback required"
    assert "getApplicationContext()" in java and "Context.WIFI_SERVICE" in java
    assert "setReferenceCounted(false)" in java, "WifiLock must be non-reference-counted"
    assert "protected void onPause()" in java, "onPause must release foreground WifiLock"
    assert "setCompanionMulticastLock(" in java, "companion MulticastLock JNI bridge required"
    assert "setCastDiscoveryMulticastLock(" in java, "Google Cast discovery MulticastLock JNI bridge required"
    assert "mCastDiscoveryMulticastWanted" in java, "Google Cast multicast bit required"
    assert "mCompanionMulticastWanted || mCastDiscoveryMulticastWanted" in java, (
        "two-bit MulticastLock mask required"
    )
    assert re.search(
        r"protected void onPause\(\).*?mCastDiscoveryMulticastWanted\s*=\s*false;",
        java,
        re.DOTALL,
    ), "onPause must clear mCastDiscoveryMulticastWanted"
    assert re.search(
        r"protected void onDestroy\(\).*?mCastDiscoveryMulticastWanted\s*=\s*false;",
        java,
        re.DOTALL,
    ), "onDestroy must clear mCastDiscoveryMulticastWanted"
    assert "createMulticastLock(" in java, "WifiManager.createMulticastLock required"
    assert "mMulticastLock.setReferenceCounted(false)" in java, "MulticastLock must be non-reference-counted"
    assert "releaseCompanionMulticastLock()" in java, "MulticastLock release helper required"
    assert re.search(
        r"protected void onPause\(\).*?releaseCompanionMulticastLock\(\)",
        java,
        re.DOTALL,
    ), "onPause must release MulticastLock"
    assert re.search(
        r"protected void onDestroy\(\).*?releaseCompanionMulticastLock\(\)",
        java,
        re.DOTALL,
    ), "onDestroy must release MulticastLock"
    assert re.search(
        r"protected void onResume\(\).*?updateCompanionMulticastLock\(\)",
        java,
        re.DOTALL,
    ), "onResume must re-acquire foreground MulticastLock when wanted"
    assert "DISPLAY_CATEGORY_PRESENTATION" in java, "DisplayManager presentation category required"
    assert "ExternalVideoPresentation extends Presentation" in java, "ExternalVideoPresentation required"
    assert "FLAG_NOT_FOCUSABLE" in java, "ExternalVideoPresentation must stay non-focusable"
    assert "nativeSetExternalDisplayState(" in java, "nativeSetExternalDisplayState JNI bridge required"
    assert "openSystemCastSettings(" in java, "openSystemCastSettings helper required"
    assert "ACTION_CAST_SETTINGS" in java and "ACTION_DISPLAY_SETTINGS" in java
    assert re.search(
        r"protected void onPause\(\).*?dismissExternalPresentation\(\)",
        java,
        re.DOTALL,
    ), "onPause must dismiss ExternalVideoPresentation to avoid WindowLeaked"
    assert re.search(
        r"protected void onDestroy\(\).*?unregisterExternalDisplayListener\(\).*?dismissExternalPresentation\(\)",
        java,
        re.DOTALL,
    ), "onDestroy must unregister DisplayListener and dismiss ExternalVideoPresentation"
    assert re.search(
        r"protected void onResume\(\).*?refreshExternalDisplay\(\).*?updateExternalPresentation\(\).*?pushActiveVideoSurface\(\)",
        java,
        re.DOTALL,
    ), "onResume must refresh, restore ExternalVideoPresentation, and push active video surface"
    assert "setOnDismissListener(" in java, "ExternalVideoPresentation must attach OnDismissListener for config-change recovery"
    assert re.search(
        r"mExternalPresentation\s*=\s*pres;.*?pres\.show\(\);",
        java,
        re.DOTALL,
    ), "mExternalPresentation must be assigned before pres.show()"
    assert re.search(
        r"private void pushActiveVideoSurface\(\).*?if \(!mInForeground\)",
        java,
        re.DOTALL,
    ), "pushActiveVideoSurface must guard against unhiding mVideoSurface while !mInForeground"
    assert "public static void setStreamKeepAlive(" in java, "setStreamKeepAlive JNI helper required"
    assert "mStreamKeepAliveWanted" in java, "mStreamKeepAliveWanted flag required for foreground sync"
    assert re.search(
        r"protected void onResume\(\).*?updateStreamKeepAliveService\(\)",
        java,
        re.DOTALL,
    ), "onResume must sync StreamKeepAliveService when mStreamKeepAliveWanted is true"
    assert re.search(
        r"updateStreamKeepAliveService\(\).*?isAutomotiveDevice\(\).*?mInForeground",
        java,
        re.DOTALL,
    ), "StreamKeepAliveService must guard AAOS and require mInForeground before starting"
    assert re.search(
        r"protected void onDestroy\(\).*?StreamKeepAliveService\.stop\(",
        java,
        re.DOTALL,
    ), "onDestroy must stop StreamKeepAliveService"
    assert "public static void setGamepadRumbleFallback(" in java, (
        "setGamepadRumbleFallback JNI helper required for handheld/API 31+ rumble"
    )
    assert "mSlotGamepadRumbleActive" in java and "mSlotInputDeviceIds" in java, (
        "per-slot rumble fallback tracking and InputDevice bindings required"
    )
    assert "findTargetGamepadDeviceLocked(" in java and "sdlCrc16(" in java, (
        "per-controller InputDevice matching required for multi-slot rumble targeting"
    )
    assert "cancelSlotRumbleLocked(" in java and "cancelAllRumbleLocked(" in java, (
        "isolated per-slot and full-stop rumble cancellation helpers required"
    )
    assert "Api26VibratorHelper" in java, "API 26 VibrationEffect must be isolated in Api26VibratorHelper"
    assert "Api31RumbleHelper" in java, "API 31 VibratorManager/CombinedVibration must be isolated in Api31RumbleHelper"
    assert "if (slot != 0)" in java, (
        "only slot 0 may fall back to the handheld device vibrator"
    )
    assert "if (!allowDeviceVibrator || mIsTv || mIsAutomotive)" in java, (
        "device vibrator fallback must never run on Android TV or AAOS"
    )
    assert "mIsTv = isTv();" in java and "mIsAutomotive = isAutomotiveDevice();" in java, (
        "mIsTv and mIsAutomotive must be cached in onCreate to avoid per-packet Binder IPC"
    )
    assert re.search(
        r"protected void onPause\(\).*?cancelGamepadRumbleFallback\(\)",
        java,
        re.DOTALL,
    ), "onPause must cancel active fallback rumble"
    assert re.search(
        r"protected void onDestroy\(\).*?cancelGamepadRumbleFallback\(\)",
        java,
        re.DOTALL,
    ), "onDestroy must cancel active fallback rumble"
    assert "public static boolean supportsGles30()" in java, (
        "supportsGles30() static JNI helper required for GLES 3.0 FSR gating"
    )
    assert "reqGlEsVersion >= 0x30000" in java, (
        "GLES 3.0 support must be detected via ActivityManager ConfigurationInfo.reqGlEsVersion >= 0x30000"
    )
    assert "public static void setVideoUpscaling(" in java, (
        "setVideoUpscaling(int mode, int sharpnessPct) JNI helper required"
    )
    assert "public static void setVideoSourceSize(" in java, (
        "setVideoSourceSize(int width, int height) JNI helper required"
    )
    assert "new VideoFsrRenderer()" in java, "OpenXCloudActivity must instantiate VideoFsrRenderer on opt-in"
    assert "normalizeUpscalingMode(" in java, (
        "OpenXCloudActivity must normalize out-of-range upscaling modes fail-closed to Off"
    )
    assert "mFsrPermanentFailure" in java and "mFsrTransientSuspended" in java, (
        "OpenXCloudActivity must distinguish permanent FSR init failure from bounded transient suspension"
    )
    assert "MAX_FSR_TRANSIENT_RECOVERIES" in java, (
        "OpenXCloudActivity must bound transient FSR recoveries"
    )
    assert "updateParameters(" in java, (
        "OpenXCloudActivity must update VideoFsrRenderer parameters live without decoder restart"
    )
    assert re.search(
        r"protected void onDestroy\(\).*?releaseFsrRenderer\(\)",
        java,
        re.DOTALL,
    ), "onDestroy must release VideoFsrRenderer to avoid EGL context leaks"

    assert VIDEO_FSR_RENDERER.is_file(), f"missing {VIDEO_FSR_RENDERER}"
    fsr_java = VIDEO_FSR_RENDERER.read_text(encoding="utf-8")
    assert "\u2014" not in fsr_java, "em dash forbidden in VideoFsrRenderer.java"
    assert "androidx." not in fsr_java, "zero AndroidX allowed in VideoFsrRenderer.java"
    assert "com.google.android.gms" not in fsr_java, "zero Play Services allowed in VideoFsrRenderer.java"
    assert "android.opengl.EGL14" in fsr_java and "android.opengl.GLES30" in fsr_java, (
        "VideoFsrRenderer must use pure Android SDK EGL14 + GLES30"
    )
    assert "GL_TEXTURE_EXTERNAL_OES" in fsr_java, (
        "VideoFsrRenderer must consume MediaCodec frames via GL_TEXTURE_EXTERNAL_OES"
    )
    assert "#version 300 es" in fsr_java, "VideoFsrRenderer shaders must target GLSL ES 3.00"
    assert "GL_OES_EGL_image_external_essl3" in fsr_java, (
        "VideoFsrRenderer must support GL_OES_EGL_image_external_essl3"
    )
    assert "GL_OES_EGL_image_external" in fsr_java, (
        "VideoFsrRenderer must keep ESSL 1.00 GL_OES_EGL_image_external fallback for legacy GLES 3.0 GPUs"
    )
    assert "err != EGL14.EGL_SUCCESS" in fsr_java, (
        "VideoFsrRenderer must treat any non-EGL_SUCCESS eglSwapBuffers error as fatal"
    )
    assert "uSharpnessScale <= 0.0001" in fsr_java, (
        "VideoFsrRenderer RCAS shader must short-circuit identity output at 0% sharpness"
    )
    assert "texture(uTex, uv)" in fsr_java, (
        "VideoFsrRenderer RCAS shader must use bilinear texture() fallback when dst exceeds FBO cap"
    )
    assert "RELEASE_TIMEOUT_MS = 1000L" in fsr_java, (
        "VideoFsrRenderer must use 1000 ms cleanup timeout"
    )
    assert "HandlerThread" in fsr_java and "quitSafely()" in fsr_java, (
        "VideoFsrRenderer must own a dedicated HandlerThread and quit cleanly on release"
    )
    assert "eglReleaseThread()" in fsr_java, (
        "VideoFsrRenderer must detach and release EGL thread state on cleanup"
    )

    assert KEEP_ALIVE_SERVICE.is_file(), f"missing {KEEP_ALIVE_SERVICE}"
    svc_java = KEEP_ALIVE_SERVICE.read_text(encoding="utf-8")
    assert "\u2014" not in svc_java, "em dash forbidden in StreamKeepAliveService.java"
    assert "androidx." not in svc_java, "zero AndroidX allowed in StreamKeepAliveService.java"
    assert 'FEATURE_AUTOMOTIVE = "android.hardware.type.automotive"' in svc_java, (
        "StreamKeepAliveService must guard AAOS with minSdk 21-safe string literal"
    )
    assert "PackageManager.FEATURE_AUTOMOTIVE" not in svc_java, (
        "StreamKeepAliveService must not reference API 23 PackageManager.FEATURE_AUTOMOTIVE"
    )
    assert "R.drawable.ic_stat_openxcloud" in svc_java, (
        "StreamKeepAliveService must use monochrome R.drawable.ic_stat_openxcloud as small icon"
    )
    assert "R.mipmap.ic_launcher" not in svc_java, (
        "StreamKeepAliveService must not use adaptive/opaque R.mipmap.ic_launcher as small icon"
    )
    assert "appCtx.startService(intent)" in svc_java, (
        "StreamKeepAliveService must use foreground startService() to avoid API 26-30 rapid-stop crash"
    )
    assert "startForegroundService(" not in svc_java, (
        "StreamKeepAliveService must not call startForegroundService() (API 26-30 RemoteServiceException on rapid stop)"
    )
    assert "Api23PendingIntentHelper" in svc_java, "API 23 PendingIntent.FLAG_IMMUTABLE must be isolated"
    assert "Api24StopHelper" in svc_java, "API 24 STOP_FOREGROUND_REMOVE must be isolated"
    assert "Api26Helper" in svc_java, "API 26 NotificationChannel must be isolated"
    assert "Api29ForegroundHelper" in svc_java, "API 29 FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK must be isolated"
    assert "FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK" in svc_java
    assert "START_NOT_STICKY" in svc_java, "StreamKeepAliveService must return START_NOT_STICKY"
    assert "onTaskRemoved(" in svc_java, "StreamKeepAliveService must clean up in onTaskRemoved"
    assert "catch (RuntimeException" in svc_java, "StreamKeepAliveService must catch RuntimeException on API 33+/34+"

    build_sh = (REPO / "release" / "scripts" / "build-android.sh").read_text(encoding="utf-8")
    assert 'llvm-nm" -D -u "$out_abi/libmain.so"' in build_sh, (
        "build-android.sh must pass -D -u to llvm-nm on stripped libmain.so"
    )
    assert 'if [[ -z $undef ]]; then' in build_sh, (
        "build-android.sh must fail closed when dynamic undefined symbol scan is empty"
    )
    assert "XC_GOOGLE_CAST_APP_ID" in build_sh, (
        "build-android.sh must forward XC_GOOGLE_CAST_APP_ID into CMake and container env"
    )
    assert '-DXC_GOOGLE_CAST_APP_ID="${XC_GOOGLE_CAST_APP_ID:-}"' not in build_sh, (
        "build-android.sh must not wipe CMake default XC_GOOGLE_CAST_APP_ID with an empty string when unset"
    )
    assert "-UXC_GOOGLE_CAST_APP_ID" in build_sh, (
        "build-android.sh must unset stale cached XC_GOOGLE_CAST_APP_ID so CMake default applies when env is unset"
    )
    cmake_root = (REPO / "CMakeLists.txt").read_text(encoding="utf-8")
    assert 'set(XC_GOOGLE_CAST_APP_ID "771890A5" CACHE STRING' in cmake_root, (
        "CMakeLists.txt must bake published OpenXCloud Google Cast App ID 771890A5 as default"
    )


def check_sdl2_java_patch():
    assert ANDROID_PATCH.is_file(), f"missing SDL2 Java patch {ANDROID_PATCH}"
    patch_text = ANDROID_PATCH.read_text(encoding="utf-8")
    assert "\u2014" not in patch_text, "em dash forbidden in SDL2 patch"
    assert "HIDDeviceManager.java" in patch_text
    assert "Build.VERSION.SDK_INT >= 33" in patch_text
    assert "RECEIVER_EXPORTED" in patch_text
    assert "RECEIVER_NOT_EXPORTED" in patch_text
    assert "SDLControllerManager.java" in patch_text
    assert "joystickDevice == null" in patch_text
    assert "new ArrayList<InputDevice.MotionRange>(rawRanges)" in patch_text
    assert "SDLAudioManager.java" in patch_text
    assert "SDLActivity.java" in patch_text
    assert "Failed to initialize USB" in patch_text
    assert "Failed to initialize Bluetooth" in patch_text
    assert "haptic.name = (name != null) ? name : \"\"" in patch_text

    sdl_java_src = REPO / "third_party" / "sdl2" / "android-project" / "app" / "src" / "main" / "java" / "org" / "libsdl" / "app"
    if sdl_java_src.is_dir() and shutil.which("patch"):
        with tempfile.TemporaryDirectory(prefix="xc-sdl-patch-") as td:
            dst = Path(td) / "org" / "libsdl" / "app"
            shutil.copytree(sdl_java_src, dst)
            res = subprocess.run(
                ["patch", "-p1", "--batch", "--forward", "--fuzz=0", "-d", td],
                input=ANDROID_PATCH.read_bytes(),
                capture_output=True,
                check=False,
            )
            assert res.returncode == 0, (
                f"sdl2-android-java.patch did not apply cleanly: {res.stderr.decode('utf-8', 'replace')}"
            )
            hid_java = (dst / "HIDDeviceManager.java").read_text(encoding="utf-8")
            assert "RECEIVER_EXPORTED" in hid_java and "RECEIVER_NOT_EXPORTED" in hid_java
            assert "Failed to initialize USB" in hid_java
            assert "Failed to initialize Bluetooth" in hid_java
            activity_java = (dst / "SDLActivity.java").read_text(encoding="utf-8")
            assert re.search(
                r"Bundle bundle = applicationInfo\.metaData;\s+"
                r"if \(bundle == null\) \{\s+(?:/\*.*?\*/\s+)?return true;",
                activity_java,
            ), "getManifestEnvironmentVariables() must return true when metaData is null"
            ctrl_java = (dst / "SDLControllerManager.java").read_text(encoding="utf-8")
            assert "if (joystickDevice == null)" in ctrl_java
            assert "new ArrayList<InputDevice.MotionRange>(rawRanges)" in ctrl_java
            assert "if (device == null)" in ctrl_java
            assert 'haptic.name = (name != null) ? name : ""' in ctrl_java


def elf_dt_needed(data):
    """Parse DT_NEEDED shared library names from a 32-bit or 64-bit little-endian ELF."""
    assert data[:4] == b"\x7fELF", "not an ELF binary"
    ei_class = data[4]
    ei_data = data[5]
    assert ei_data == 1, f"expected little-endian ELF, got ei_data={ei_data}"
    if ei_class == 1:
        e_shoff, = struct.unpack_from("<I", data, 32)
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 46)
        sh_fmt = "<IIIIIIIIII"
        dyn_fmt = "<ii"
        dyn_size = 8
    elif ei_class == 2:
        e_shoff, = struct.unpack_from("<Q", data, 40)
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
        sh_fmt = "<IIQQQQIIQQ"
        dyn_fmt = "<qq"
        dyn_size = 16
    else:
        raise AssertionError(f"unsupported ELF class {ei_class}")

    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sections.append(struct.unpack_from(sh_fmt, data, off))

    needed = []
    for sec in sections:
        sh_type = sec[1]
        if sh_type != 6:  # SHT_DYNAMIC
            continue
        sh_offset = sec[4]
        sh_size = sec[5]
        sh_link = sec[6]
        strtab = sections[sh_link]
        str_off = strtab[4]
        str_size = strtab[5]
        str_bytes = data[str_off : str_off + str_size]
        for pos in range(sh_offset, sh_offset + sh_size, dyn_size):
            d_tag, d_val = struct.unpack_from(dyn_fmt, data, pos)
            if d_tag == 0:  # DT_NULL
                break
            if d_tag == 1:  # DT_NEEDED
                end = str_bytes.find(b"\x00", d_val)
                name = str_bytes[d_val : (end if end != -1 else len(str_bytes))]
                needed.append(name.decode("utf-8", "replace"))
    return needed


def elf_dynsym_symbols(data):
    """Parse defined and undefined dynamic symbol names from a 32-bit or 64-bit little-endian ELF."""
    assert data[:4] == b"\x7fELF", "not an ELF binary"
    ei_class = data[4]
    ei_data = data[5]
    assert ei_data == 1, f"expected little-endian ELF, got ei_data={ei_data}"
    if ei_class == 1:
        e_shoff, = struct.unpack_from("<I", data, 32)
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 46)
        sh_fmt = "<IIIIIIIIII"
        sym_fmt = "<IIIBBH"
        sym_size = 16
        shndx_idx = 5
    elif ei_class == 2:
        e_shoff, = struct.unpack_from("<Q", data, 40)
        e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
        sh_fmt = "<IIQQQQIIQQ"
        sym_fmt = "<IBBHQQ"
        sym_size = 24
        shndx_idx = 3
    else:
        raise AssertionError(f"unsupported ELF class {ei_class}")

    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sections.append(struct.unpack_from(sh_fmt, data, off))

    defined = set()
    undefined = set()
    for sec in sections:
        sh_type = sec[1]
        if sh_type != 11:  # SHT_DYNSYM
            continue
        sh_offset = sec[4]
        sh_size = sec[5]
        sh_link = sec[6]
        strtab = sections[sh_link]
        str_off = strtab[4]
        str_size = strtab[5]
        str_bytes = data[str_off : str_off + str_size]
        for pos in range(sh_offset, sh_offset + sh_size, sym_size):
            fields = struct.unpack_from(sym_fmt, data, pos)
            st_name = fields[0]
            st_shndx = fields[shndx_idx]
            if st_name == 0:
                continue
            end = str_bytes.find(b"\x00", st_name)
            name = str_bytes[st_name : (end if end != -1 else len(str_bytes))].decode("utf-8", "replace")
            if not name:
                continue
            if st_shndx == 0:
                undefined.add(name)
            else:
                defined.add(name)
    return defined, undefined


def check_no_static_aaudio_linkage():
    android_cmake = (REPO / "platforms" / "android" / "CMakeLists.txt").read_text(encoding="utf-8")
    assert "adapters/android_aaudio_sink.cpp" in android_cmake, (
        "android/CMakeLists.txt must compile adapters/android_aaudio_sink.cpp"
    )
    assert "adapters/android_audio_ring.cpp" in android_cmake, (
        "android/CMakeLists.txt must compile adapters/android_audio_ring.cpp"
    )
    for cmake_path in (REPO / "platforms" / "android" / "CMakeLists.txt", REPO / "CMakeLists.txt"):
        text = cmake_path.read_text(encoding="utf-8")
        non_comment = "\n".join(line.split("#", 1)[0] for line in text.splitlines())
        assert "-laaudio" not in non_comment, f"{cmake_path} must never link -laaudio (breaks minSdk 21)"
        for block in re.findall(r"target_link_libraries\s*\((.*?)\)", non_comment, re.DOTALL):
            assert not re.search(r"\baaudio\b", block), (
                f"{cmake_path} must never link aaudio in target_link_libraries (breaks minSdk 21): {block}"
            )


def check_built_apks():
    dist = REPO / "dist"
    for name in (f"OpenXCloud_{VERSION}_android.apk", f"OpenXCloud_{VERSION}_android-debug.apk"):
        apk = dist / name
        if not apk.is_file():
            continue
        with zipfile.ZipFile(apk, "r") as zf:
            entries = {info.filename: info for info in zf.infolist()}
            assert "classes.dex" in entries, f"{name}: missing classes.dex"
            assert "AndroidManifest.xml" in entries, f"{name}: missing AndroidManifest.xml"
            assert "res/xml/automotive_app_desc.xml" in entries, (
                f"{name}: missing compiled res/xml/automotive_app_desc.xml"
            )
            assert "assets/ca-certificates.crt" in entries, f"{name}: missing bundled CA store"
            assert "assets/fonts/DejaVuSans.ttf" in entries, f"{name}: missing bundled DejaVuSans.ttf"
            assert "assets/fonts/DejaVuSans-Bold.ttf" in entries, f"{name}: missing bundled DejaVuSans-Bold.ttf"
            assert "assets/logo.png" in entries, f"{name}: missing bundled logo.png"
            dex_bytes = zf.read("classes.dex")
            for marker in (
                b"setVideoVisible",
                b"setVideoUpscaling",
                b"supportsGles30",
                b"VideoFsrRenderer",
                b"setStreamKeepAlive",
                b"setGamepadRumbleFallback",
                b"StreamKeepAliveService",
                b"reportStartupFailure",
                b"AudioTrack init failed: ",
                b"nativeSetExternalDisplayState",
                b"openSystemCastSettings",
                b"isAutomotiveDevice",
                b"isAutomotive",
            ):
                assert marker in dex_bytes, f"{name}: classes.dex missing patched symbol {marker!r}"
            assert any(k.endswith("tv_banner.png") for k in entries), f"{name}: missing tv_banner.png"
            assert any(k.startswith("META-INF/") and k.endswith(".SF") for k in entries), (
                f"{name}: missing v1 signature for Android 5/6 compatibility"
            )
            for abi in EXPECTED_ABIS:
                for so in EXPECTED_SOS:
                    rel = f"lib/{abi}/{so}"
                    assert rel in entries, f"{name}: missing {rel}"
                    assert entries[rel].compress_type == zipfile.ZIP_STORED, (
                        f"{name}: {rel} must be stored uncompressed for page alignment"
                    )
                    if so == "libmain.so":
                        elf_bytes = zf.read(rel)
                        needed = elf_dt_needed(elf_bytes)
                        assert "liblog.so" in needed, f"{name}: {rel} unexpected DT_NEEDED={needed}"
                        assert "libaaudio.so" not in needed, (
                            f"{name}: {rel} must never carry DT_NEEDED libaaudio.so (breaks minSdk 21)"
                        )
                        defined_syms, undef_syms = elf_dynsym_symbols(elf_bytes)
                        assert "AMediaCodec_setOutputSurface" not in undef_syms, (
                            f"{name}: {rel} must never carry a direct undefined AMediaCodec_setOutputSurface "
                            "reference (absent in API 21-23 libmediandk.so; must use runtime dlsym)"
                        )
                        assert "AMediaFormat_getRect" not in undef_syms, (
                            f"{name}: {rel} must never carry a direct undefined AMediaFormat_getRect "
                            "reference (absent in API 21-27 libmediandk.so; must use runtime dlsym)"
                        )
                        for req_sym in (
                            "SDL_main",
                            "Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetVideoSurface",
                            "Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetSafeInsets",
                            "Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetExternalDisplayState",
                        ):
                            assert req_sym in defined_syms, (
                                f"{name}: {rel} missing required exported symbol {req_sym}"
                            )


def check_android_openssl_version():
    fetch_text = FETCH_DEPS.read_text(encoding="utf-8")
    assert "openssl-3.5.0" not in fetch_text, (
        "fetch-deps.sh must not fetch vulnerable OpenSSL 3.5.0 (Issue #87 armeabi-v7a SIGSEGV)"
    )
    matches = re.findall(
        r"openssl/releases/download/openssl-(\d+)\.(\d+)\.(\d+)/openssl-\1\.\2\.\3\.tar\.gz",
        fetch_text,
    )
    assert len(matches) == 1, f"expected one OpenSSL release tarball URL in {FETCH_DEPS}, found {matches!r}"
    version = tuple(int(part) for part in matches[0])
    assert version >= (3, 5, 1), (
        f"Android OpenSSL {'.'.join(matches[0])} must be >= 3.5.1 to include the ARMv7 "
        "aes_v8_set_encrypt_key adr r3, .Lrcon fix (Issue #87)"
    )

    cmake = (REPO / "CMakeLists.txt").read_text(encoding="utf-8")
    ldc_blocks = re.findall(
        r"set_target_properties\(LibDataChannel::LibDataChannel PROPERTIES(.*?)\)",
        cmake,
        re.DOTALL,
    )
    android_blocks = [b for b in ldc_blocks if "${LDC_PREFIX}/lib/libdatachannel.a" in b]
    assert len(android_blocks) == 1, f"expected 1 Android LibDataChannel block, got {len(android_blocks)}"
    android_props = android_blocks[0]
    assert "${LDC_PREFIX}/include" in android_props, android_props
    assert "${TP}/libdatachannel/include" not in android_props, (
        "Android LibDataChannel must resolve rtc/ headers from LDC_PREFIX/include, not unpatched third_party/libdatachannel/include"
    )


def main():
    check_manifest()
    check_resources_and_activity()
    check_sdl2_java_patch()
    check_android_openssl_version()
    check_no_static_aaudio_linkage()
    check_built_apks()
    print("android packaging checks passed")


if __name__ == "__main__":
    main()
