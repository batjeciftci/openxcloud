#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "adapters/ss4s_media_sink.hpp"

#include <dlfcn.h>

#include "ports/log_port.hpp"

namespace xs {

namespace {

// Look up an NDL symbol across the already-loaded SS4S NDL module first, then NDL v2
// (webOS 5+) and NDL v1 (webOS 3.5-4) shared libraries.
void *resolve_ndl_symbol(const char *name, const char **source_out = nullptr) {
    if (void *sym = dlsym(RTLD_DEFAULT, name)) {
        if (source_out) *source_out = "RTLD_DEFAULT";
        return sym;
    }
    static constexpr const char *kLibs[] = {"libNDL_directmedia2.so.1", "libNDL_directmedia.so.1"};
    for (const char *lib_name : kLibs) {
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

}  // namespace

// LG's NDL_DirectAudioCheckBufferSize (bytes still queued for playback), looked up at runtime
// so the app still starts where it doesn't exist. Returns -1 when unavailable.
int ndl_audio_buffered(unsigned int *remain) {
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

// NDL's common SetArea API is exported by both NDL v1 (webOS 3.5-4) and v2 (webOS 5+), but SS4S's
// NDL modules do not expose SetDisplayArea. Look it up at runtime so PiP degrades gracefully where
// the symbol is missing; coordinates use NDL's 1920x1080 reference plane.
int ndl_video_set_area(int x, int y, int w, int h) {
    using Fn = int (*)(int, int, int, int);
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

}  // namespace xs
