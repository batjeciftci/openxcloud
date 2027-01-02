#include "adapters/android_jni_bridge.hpp"

#if defined(__ANDROID__)

#include <SDL2/SDL.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

#include "ports/log_port.hpp"

namespace xs::android::jni {
namespace {

constexpr const char *kActivityClassName = "io/github/batjeciftci/openxcloud/OpenXCloudActivity";

std::mutex g_jni_mutex;
JavaVM *g_vm = nullptr;
jclass g_activity_class = nullptr;
jmethodID g_rumble_fallback_mid = nullptr;

std::mutex g_surface_mutex;
ANativeWindow *g_video_window = nullptr;
uint64_t g_surface_gen = 0;
std::function<void(bool, uint64_t)> g_surface_cb;

std::atomic<int> g_inset_top{0};
std::atomic<int> g_inset_right{0};
std::atomic<int> g_inset_bottom{0};
std::atomic<int> g_inset_left{0};
std::atomic<uint64_t> g_inset_gen{0};

std::atomic<bool> g_external_display_active{false};
std::atomic<int> g_external_display_w{0};
std::atomic<int> g_external_display_h{0};
std::atomic<uint32_t> g_external_display_gen{0};

class ScopedJniEnv {
public:
    ScopedJniEnv() {
        JavaVM *vm = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_jni_mutex);
            vm = g_vm;
        }
        if (!vm) {
            env_ = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
            return;
        }
        const jint status = vm->GetEnv(reinterpret_cast<void **>(&env_), JNI_VERSION_1_6);
        if (status == JNI_OK) return;
        if (status == JNI_EDETACHED) {
            if (vm->AttachCurrentThread(&env_, nullptr) == JNI_OK) {
                vm_ = vm;
                attached_ = true;
            } else {
                env_ = nullptr;
            }
        } else {
            env_ = nullptr;
        }
    }

    ~ScopedJniEnv() {
        if (attached_ && vm_) vm_->DetachCurrentThread();
    }

    ScopedJniEnv(const ScopedJniEnv &) = delete;
    ScopedJniEnv &operator=(const ScopedJniEnv &) = delete;

    JNIEnv *get() const { return env_; }

private:
    JavaVM *vm_ = nullptr;
    JNIEnv *env_ = nullptr;
    bool attached_ = false;
};

jclass get_activity_class(JNIEnv *env) {
    {
        std::lock_guard<std::mutex> lock(g_jni_mutex);
        if (g_activity_class) return g_activity_class;
    }
    if (!env) return nullptr;
    jclass local = env->FindClass(kActivityClassName);
    if (!local) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return nullptr;
    }
    jclass global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    std::lock_guard<std::mutex> lock(g_jni_mutex);
    if (!g_activity_class) {
        g_activity_class = global;
    } else if (global) {
        env->DeleteGlobalRef(global);
    }
    return g_activity_class;
}

bool call_static_bool(const char *method_name, bool fallback) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return fallback;
    jmethodID mid = env->GetStaticMethodID(cls, method_name, "()Z");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return fallback;
    }
    const jboolean val = env->CallStaticBooleanMethod(cls, mid);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return fallback;
    }
    return val != JNI_FALSE;
}

int call_static_int(const char *method_name, int fallback) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return fallback;
    jmethodID mid = env->GetStaticMethodID(cls, method_name, "()I");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return fallback;
    }
    const jint val = env->CallStaticIntMethod(cls, mid);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return fallback;
    }
    return static_cast<int>(val);
}

std::string call_static_string(const char *method_name, const std::string &fallback) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return fallback;
    jmethodID mid = env->GetStaticMethodID(cls, method_name, "()Ljava/lang/String;");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return fallback;
    }
    auto jstr = static_cast<jstring>(env->CallStaticObjectMethod(cls, mid));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        if (jstr) env->DeleteLocalRef(jstr);
        return fallback;
    }
    if (!jstr) return fallback;
    const char *chars = env->GetStringUTFChars(jstr, nullptr);
    std::string out = chars ? std::string(chars) : fallback;
    if (chars) env->ReleaseStringUTFChars(jstr, chars);
    env->DeleteLocalRef(jstr);
    return out;
}

jstring utf8_to_jstring(JNIEnv *env, const std::string &text) {
    if (!env || text.empty()) return nullptr;
    std::vector<jchar> utf16;
    utf16.reserve(text.size());
    const size_t n = text.size();
    size_t i = 0;
    while (i < n) {
        const unsigned char c0 = static_cast<unsigned char>(text[i]);
        uint32_t cp = 0xFFFDu;
        if (c0 < 0x80u) {
            cp = c0;
            ++i;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < n) {
            const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            if ((c1 & 0xC0u) == 0x80u) {
                cp = ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
                if (cp < 0x80u) cp = 0xFFFDu;
                i += 2;
            } else {
                ++i;
            }
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < n) {
            const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
            if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u) {
                cp = ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
                if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) cp = 0xFFFDu;
                i += 3;
            } else {
                ++i;
            }
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < n) {
            const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
            const unsigned char c3 = static_cast<unsigned char>(text[i + 3]);
            if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u && (c3 & 0xC0u) == 0x80u) {
                cp = ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
                if (cp < 0x10000u || cp > 0x10FFFFu) cp = 0xFFFDu;
                i += 4;
            } else {
                ++i;
            }
        } else {
            ++i;
        }
        if (cp <= 0xFFFFu) {
            utf16.push_back(static_cast<jchar>(cp));
        } else {
            cp -= 0x10000u;
            utf16.push_back(static_cast<jchar>(0xD800u + (cp >> 10)));
            utf16.push_back(static_cast<jchar>(0xDC00u + (cp & 0x3FFu)));
        }
    }
    jstring jstr = env->NewString(utf16.data(), static_cast<jsize>(utf16.size()));
    if (!jstr && env->ExceptionCheck()) env->ExceptionClear();
    return jstr;
}

}  // namespace

bool init() {
    JNIEnv *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
    if (!env) return false;
    JavaVM *vm = nullptr;
    if (env->GetJavaVM(&vm) == JNI_OK && vm) {
        std::lock_guard<std::mutex> lock(g_jni_mutex);
        g_vm = vm;
    }
    return get_activity_class(env) != nullptr;
}

ANativeWindow *acquire_video_window(uint64_t *generation_out) {
    std::lock_guard<std::mutex> lock(g_surface_mutex);
    if (!g_video_window) {
        if (generation_out) *generation_out = 0;
        return nullptr;
    }
    ANativeWindow_acquire(g_video_window);
    if (generation_out) *generation_out = g_surface_gen;
    return g_video_window;
}

void set_video_surface_callback(std::function<void(bool ready, uint64_t generation)> cb) {
    bool ready = false;
    uint64_t gen = 0;
    std::function<void(bool, uint64_t)> copy;
    {
        std::lock_guard<std::mutex> lock(g_surface_mutex);
        g_surface_cb = std::move(cb);
        ready = g_video_window != nullptr;
        gen = g_surface_gen;
        if (ready) copy = g_surface_cb;
    }
    if (ready && copy) copy(true, gen);
}

void set_video_visible(bool visible) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setVideoVisible", "(Z)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, visible ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_video_rect(int x, int y, int w, int h) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setVideoRect", "(IIII)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, static_cast<jint>(x), static_cast<jint>(y), static_cast<jint>(w),
                              static_cast<jint>(h));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_video_canvas_size(int w, int h) {
    if (w <= 0 || h <= 0) return;
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setVideoCanvasSize", "(II)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, static_cast<jint>(w), static_cast<jint>(h));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_video_aspect_mode(int mode) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setVideoAspectMode", "(I)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, static_cast<jint>(mode));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_video_upscaling(int mode, int sharpness_pct) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setVideoUpscaling", "(II)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, static_cast<jint>(mode), static_cast<jint>(sharpness_pct));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_video_source_size(int width, int height) {
    if (width <= 0 || height <= 0) return;
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setVideoSourceSize", "(II)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, static_cast<jint>(width), static_cast<jint>(height));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

bool supports_gles30() { return call_static_bool("supportsGles30", false); }

void set_streaming_orientation(bool streaming) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setStreamingOrientation", "(Z)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, streaming ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_streaming_wifi_lock(bool active) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setStreamingWifiLock", "(Z)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, active ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_stream_keep_alive(bool active) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setStreamKeepAlive", "(Z)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, active ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_companion_multicast_lock(bool active) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setCompanionMulticastLock", "(Z)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, active ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_cast_discovery_multicast_lock(bool active) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "setCastDiscoveryMulticastLock", "(Z)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, active ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void set_gamepad_rumble_fallback(int slot, const std::string &device_name, uint16_t vendor_id,
                                 uint16_t product_id, uint16_t descriptor_crc16, int low_pct,
                                 int high_pct, int duration_ms, bool allow_device_vibrator) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_jni_mutex);
        mid = g_rumble_fallback_mid;
    }
    if (!mid) {
        mid = env->GetStaticMethodID(cls, "setGamepadRumbleFallback", "(ILjava/lang/String;IIIIIIZ)V");
        if (!mid) {
            if (env->ExceptionCheck()) env->ExceptionClear();
            return;
        }
        std::lock_guard<std::mutex> lock(g_jni_mutex);
        g_rumble_fallback_mid = mid;
    }
    jstring jname = device_name.empty() ? nullptr : utf8_to_jstring(env, device_name);
    env->CallStaticVoidMethod(cls, mid, static_cast<jint>(slot), jname,
                              static_cast<jint>(vendor_id), static_cast<jint>(product_id),
                              static_cast<jint>(descriptor_crc16), static_cast<jint>(low_pct),
                              static_cast<jint>(high_pct), static_cast<jint>(duration_ms),
                              allow_device_vibrator ? JNI_TRUE : JNI_FALSE);
    if (jname) env->DeleteLocalRef(jname);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void cancel_gamepad_rumble_fallback(int slot) {
    if (slot < 0) return;
    set_gamepad_rumble_fallback(slot, {}, 0, 0, 0, 0, 0, 0, false);
}

void cancel_all_gamepad_rumble_fallback() {
    set_gamepad_rumble_fallback(-1, {}, 0, 0, 0, 0, 0, 0, false);
}

bool external_display_active() {
    return g_external_display_active.load(std::memory_order_acquire);
}

ExternalDisplaySize external_display_size() {
    if (!g_external_display_active.load(std::memory_order_acquire)) return {};
    return {
        g_external_display_w.load(std::memory_order_acquire),
        g_external_display_h.load(std::memory_order_acquire),
    };
}

uint32_t external_display_generation() {
    return g_external_display_gen.load(std::memory_order_acquire);
}

bool open_system_cast_settings() { return call_static_bool("openSystemCastSettings", false); }

SafeInsetsPx get_safe_insets_px() {
    return {
        g_inset_top.load(std::memory_order_acquire),
        g_inset_right.load(std::memory_order_acquire),
        g_inset_bottom.load(std::memory_order_acquire),
        g_inset_left.load(std::memory_order_acquire),
    };
}

uint64_t safe_insets_generation() { return g_inset_gen.load(std::memory_order_acquire); }

void report_startup_failure(const std::string &reason) {
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return;
    jmethodID mid = env->GetStaticMethodID(cls, "reportStartupFailure", "(Ljava/lang/String;)V");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    jstring jreason = env->NewStringUTF(reason.c_str());
    if (!jreason) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(cls, mid, jreason);
    env->DeleteLocalRef(jreason);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

std::string get_files_dir() { return call_static_string("getFilesDirPath", "."); }

bool is_wifi() { return call_static_bool("isWifi", false); }

int get_link_hint() { return call_static_int("getLinkHint", 0); }

std::string get_locale() { return call_static_string("getLocale", "en-US"); }

int get_tz_offset_minutes() { return call_static_int("getTzOffsetMinutes", 0); }

bool open_url(const std::string &url) {
    if (url.empty()) return false;
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return false;
    jmethodID mid = env->GetStaticMethodID(cls, "openUrl", "(Ljava/lang/String;)Z");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return false;
    }
    jstring jurl = env->NewStringUTF(url.c_str());
    if (!jurl) return false;
    const jboolean ok = env->CallStaticBooleanMethod(cls, mid, jurl);
    env->DeleteLocalRef(jurl);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    return ok != JNI_FALSE;
}

bool copy_to_clipboard(const std::string &text) {
    if (text.empty()) return false;
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return false;
    jmethodID mid = env->GetStaticMethodID(cls, "copyToClipboard", "(Ljava/lang/String;)Z");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return false;
    }
    jstring jtext = env->NewStringUTF(text.c_str());
    if (!jtext) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return false;
    }
    const jboolean ok = env->CallStaticBooleanMethod(cls, mid, jtext);
    env->DeleteLocalRef(jtext);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    return ok != JNI_FALSE;
}

bool is_tv() { return call_static_bool("isTv", false); }

bool is_automotive() { return call_static_bool("isAutomotive", false); }

bool has_touchscreen() { return call_static_bool("hasTouchscreen", false); }

int get_smallest_screen_width_dp() { return call_static_int("getSmallestScreenWidthDp", 0); }

DisplayMetrics get_display_metrics() {
    DisplayMetrics out;
    ScopedJniEnv scoped;
    JNIEnv *env = scoped.get();
    jclass cls = get_activity_class(env);
    if (!env || !cls) return out;
    jmethodID mid = env->GetStaticMethodID(cls, "getDisplayMetrics", "()[I");
    if (!mid) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return out;
    }
    jintArray arr = static_cast<jintArray>(env->CallStaticObjectMethod(cls, mid));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        if (arr) env->DeleteLocalRef(arr);
        return out;
    }
    if (!arr) return out;
    if (env->GetArrayLength(arr) >= 5) {
        jint vals[5] = {};
        env->GetIntArrayRegion(arr, 0, 5, vals);
        if (!env->ExceptionCheck()) {
            out.width_px = vals[0];
            out.height_px = vals[1];
            out.xdpi = vals[2];
            out.ydpi = vals[3];
            out.density_dpi = vals[4];
        } else {
            env->ExceptionClear();
        }
    }
    env->DeleteLocalRef(arr);
    return out;
}

int get_api_level() { return call_static_int("getApiLevel", 21); }

std::string get_device_model() { return call_static_string("getDeviceModel", ""); }

bool is_debug_build() { return call_static_bool("isDebugBuild", false); }

bool is_debug_diagnostics_requested() { return call_static_bool("isDebugDiagnosticsRequested", false); }

}  // namespace xs::android::jni

extern "C" JNIEXPORT void JNICALL
Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetVideoSurface(JNIEnv *env, jclass,
                                                                               jobject surface) {
    ANativeWindow *next = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    ANativeWindow *prev = nullptr;
    uint64_t gen = 0;
    bool changed = false;
    std::function<void(bool, uint64_t)> cb;
    {
        std::lock_guard<std::mutex> lock(xs::android::jni::g_surface_mutex);
        prev = xs::android::jni::g_video_window;
        if (next != prev) {
            ++xs::android::jni::g_surface_gen;
            xs::android::jni::g_video_window = next;
            changed = true;
        }
        gen = xs::android::jni::g_surface_gen;
        cb = xs::android::jni::g_surface_cb;
    }
    // When next == prev, prev holds the existing reference and next is the extra ref acquired above.
    if (changed) {
        if (prev) ANativeWindow_release(prev);
        LOGI("video", "Android video surface %s (gen=%llu)", next ? "ready" : "destroyed",
             static_cast<unsigned long long>(gen));
    } else if (next) {
        ANativeWindow_release(next);
    }
    if (cb) cb(next != nullptr, gen);
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetSafeInsets(JNIEnv *, jclass, jint top,
                                                                             jint right, jint bottom,
                                                                             jint left) {
    const int t = top > 0 ? static_cast<int>(top) : 0;
    const int r = right > 0 ? static_cast<int>(right) : 0;
    const int b = bottom > 0 ? static_cast<int>(bottom) : 0;
    const int l = left > 0 ? static_cast<int>(left) : 0;
    const bool changed = (t != xs::android::jni::g_inset_top.load(std::memory_order_relaxed) ||
                          r != xs::android::jni::g_inset_right.load(std::memory_order_relaxed) ||
                          b != xs::android::jni::g_inset_bottom.load(std::memory_order_relaxed) ||
                          l != xs::android::jni::g_inset_left.load(std::memory_order_relaxed));
    xs::android::jni::g_inset_top.store(t, std::memory_order_release);
    xs::android::jni::g_inset_right.store(r, std::memory_order_release);
    xs::android::jni::g_inset_bottom.store(b, std::memory_order_release);
    xs::android::jni::g_inset_left.store(l, std::memory_order_release);
    if (changed) xs::android::jni::g_inset_gen.fetch_add(1, std::memory_order_acq_rel);
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_batjeciftci_openxcloud_OpenXCloudActivity_nativeSetExternalDisplayState(
    JNIEnv *, jclass, jboolean active, jint width, jint height) {
    const bool act = active != JNI_FALSE;
    const int w = (act && width > 0) ? static_cast<int>(width) : 0;
    const int h = (act && height > 0) ? static_cast<int>(height) : 0;
    const bool prev_act = xs::android::jni::g_external_display_active.load(std::memory_order_relaxed);
    const int prev_w = xs::android::jni::g_external_display_w.load(std::memory_order_relaxed);
    const int prev_h = xs::android::jni::g_external_display_h.load(std::memory_order_relaxed);
    xs::android::jni::g_external_display_w.store(w, std::memory_order_release);
    xs::android::jni::g_external_display_h.store(h, std::memory_order_release);
    xs::android::jni::g_external_display_active.store(act, std::memory_order_release);
    if (act != prev_act || w != prev_w || h != prev_h) {
        xs::android::jni::g_external_display_gen.fetch_add(1, std::memory_order_acq_rel);
        LOGI("video", "Android external display %s (%dx%d)", act ? "active" : "inactive", w, h);
        if (SDL_WasInit(SDL_INIT_EVENTS) != 0) {
            SDL_Event wake{};
            wake.type = SDL_USEREVENT;
            SDL_PushEvent(&wake);
        }
    }
}

#endif  // defined(__ANDROID__)
