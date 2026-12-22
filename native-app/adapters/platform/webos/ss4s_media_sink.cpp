#include "adapters/platform/webos/ss4s_media_sink.hpp"

#include <dlfcn.h>

#include "core/ports/log_port.hpp"

namespace xs {

// LG's NDL_DirectAudioCheckBufferSize (bytes still queued for playback), looked up at runtime
// so the app still starts where it doesn't exist. Returns -1 when unavailable.
int ndl_audio_buffered(unsigned int *remain) {
    using Fn = int (*)(unsigned int *);
    static Fn fn = [] {
        void *lib = dlopen("libNDL_directmedia.so.1", RTLD_NOW | RTLD_GLOBAL);
        Fn f = lib ? reinterpret_cast<Fn>(dlsym(lib, "NDL_DirectAudioCheckBufferSize")) : nullptr;
        LOGI("audio", "NDL audio buffer level %s", f ? "available" : "unavailable: no audio trimming");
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
        void *lib = dlopen("libNDL_directmedia.so.1", RTLD_NOW | RTLD_GLOBAL);
        Fn f = lib ? reinterpret_cast<Fn>(dlsym(lib, "NDL_DirectVideoSetArea")) : nullptr;
        LOGI("video", "NDL DirectVideoSetArea %s", f ? "available" : "unavailable: PiP falls back to paused");
        return f;
    }();
    return fn ? fn(x, y, w, h) : -1;
}

}  // namespace xs
