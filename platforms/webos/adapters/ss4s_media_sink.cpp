#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "adapters/ss4s_media_sink.hpp"
#include "adapters/webos_output_modules.hpp"

#include <dlfcn.h>

#include "ports/log_port.hpp"

namespace xs {

namespace {

void *resolve_symbol_from(const char *name, const char *const *libs, size_t lib_count,
                          const char **source_out = nullptr) {
    if (void *sym = dlsym(RTLD_DEFAULT, name)) {
        if (source_out) *source_out = "RTLD_DEFAULT";
        return sym;
    }
    for (size_t i = 0; i < lib_count; ++i) {
        const char *lib_name = libs[i];
        if (void *lib = dlopen(lib_name, RTLD_NOW | RTLD_GLOBAL)) {
            if (void *sym = dlsym(lib, name)) {
                if (source_out) *source_out = lib_name;
                return sym;
            }
            dlclose(lib);
        }
    }
    if (source_out) *source_out = nullptr;
    return nullptr;
}

// Look up an NDL symbol across the already-loaded SS4S NDL module first, then NDL v2
// (webOS 5+) and NDL v1 (webOS 3.5-4) shared libraries.
void *resolve_ndl_symbol(const char *name, const char **source_out = nullptr) {
    static constexpr const char *kLibs[] = {"libNDL_directmedia2.so.1", "libNDL_directmedia.so.1"};
    return resolve_symbol_from(name, kLibs, sizeof(kLibs) / sizeof(kLibs[0]), source_out);
}

void *resolve_lgnc_symbol(const char *name, const char **source_out = nullptr) {
    static constexpr const char *kLibs[] = {"liblgncopenapi.so.2"};
    return resolve_symbol_from(name, kLibs, sizeof(kLibs) / sizeof(kLibs[0]), source_out);
}

}  // namespace

// LG's NDL_DirectAudioCheckBufferSize (bytes still queued for playback), looked up at runtime
// so the app still starts where it doesn't exist. Only queried when an NDL audio module is active
// so PulseAudio fallback never loads or touches uninitialized NDL/libkadaptor libraries.
int ndl_audio_buffered(unsigned int *remain) {
    if (!webos::is_ndl_module_name(SS4S_GetAudioModuleName())) return -1;
    using Fn = int (*)(unsigned int *);
    static Fn fn = [] {
        const char *source = nullptr;
        Fn f = reinterpret_cast<Fn>(resolve_ndl_symbol("NDL_DirectAudioCheckBufferSize", &source));
        if (f) {
            LOGI("audio", "NDL audio buffer level available (%s)", source);
        } else {
            LOGI("audio", "NDL audio buffer level unavailable: no audio trimming");
        }
        return f;
    }();
    return fn ? fn(remain) : -1;
}

// Display-area resize for PiP/fullscreen on the active hardware video backend (NDL v1/v2 or LGNC),
// using the 1920x1080 reference plane. Never loads NDL when LGNC or another backend is active.
int ndl_video_set_area(int x, int y, int w, int h) {
    using Fn = int (*)(int, int, int, int);
    switch (webos::video_area_backend_for_module(SS4S_GetVideoModuleName())) {
        case webos::VideoAreaBackend::Ndl: {
            static Fn fn = [] {
                const char *source = nullptr;
                Fn f = reinterpret_cast<Fn>(resolve_ndl_symbol("NDL_DirectVideoSetArea", &source));
                if (f) {
                    LOGI("video", "NDL DirectVideoSetArea available (%s)", source);
                } else {
                    LOGI("video", "NDL DirectVideoSetArea unavailable: PiP falls back to paused");
                }
                return f;
            }();
            return fn ? fn(x, y, w, h) : -1;
        }
        case webos::VideoAreaBackend::Lgnc: {
            static Fn fn = [] {
                const char *source = nullptr;
                Fn f = reinterpret_cast<Fn>(
                    resolve_lgnc_symbol("_LGNC_DIRECTVIDEO_SetDisplayWindow", &source));
                if (f) {
                    LOGI("video", "LGNC DirectVideo SetDisplayWindow available (%s)", source);
                } else {
                    LOGI("video", "LGNC DirectVideo SetDisplayWindow unavailable: PiP falls back to paused");
                }
                return f;
            }();
            return fn ? fn(x, y, w, h) : -1;
        }
        case webos::VideoAreaBackend::None:
        default:
            return -1;
    }
}

}  // namespace xs
