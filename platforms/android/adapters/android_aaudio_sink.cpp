#include "adapters/android_aaudio_sink.hpp"

#if defined(__ANDROID__)

#include <dlfcn.h>

#include <algorithm>

#include "ports/log_port.hpp"

namespace xs::android {
namespace {

struct LoadedAAudioApi {
    bool loaded = false;
    // Intentionally retained for process lifetime; never unload libaaudio.so on Android M+.
    void *handle = nullptr;

    aaudio_result_t (*create_stream_builder)(AAudioStreamBuilder **) = nullptr;
    aaudio_result_t (*builder_delete)(AAudioStreamBuilder *) = nullptr;
    aaudio_result_t (*builder_open_stream)(AAudioStreamBuilder *, AAudioStream **) = nullptr;
    void (*builder_set_direction)(AAudioStreamBuilder *, aaudio_direction_t) = nullptr;
    void (*builder_set_sample_rate)(AAudioStreamBuilder *, int32_t) = nullptr;
    void (*builder_set_channel_count)(AAudioStreamBuilder *, int32_t) = nullptr;
    void (*builder_set_format)(AAudioStreamBuilder *, aaudio_format_t) = nullptr;
    void (*builder_set_sharing_mode)(AAudioStreamBuilder *, aaudio_sharing_mode_t) = nullptr;
    void (*builder_set_performance_mode)(AAudioStreamBuilder *, aaudio_performance_mode_t) = nullptr;
    void (*builder_set_data_callback)(AAudioStreamBuilder *, AAudioStream_dataCallback, void *) = nullptr;
    void (*builder_set_error_callback)(AAudioStreamBuilder *, AAudioStream_errorCallback, void *) = nullptr;
    void (*builder_set_usage)(AAudioStreamBuilder *, aaudio_usage_t) = nullptr;
    void (*builder_set_content_type)(AAudioStreamBuilder *, aaudio_content_type_t) = nullptr;

    aaudio_result_t (*close)(AAudioStream *) = nullptr;
    aaudio_result_t (*request_start)(AAudioStream *) = nullptr;
    aaudio_result_t (*request_stop)(AAudioStream *) = nullptr;
    int32_t (*get_frames_per_burst)(AAudioStream *) = nullptr;
    aaudio_result_t (*set_buffer_size_in_frames)(AAudioStream *, int32_t) = nullptr;
    int32_t (*get_buffer_size_in_frames)(AAudioStream *) = nullptr;
    int32_t (*get_buffer_capacity_in_frames)(AAudioStream *) = nullptr;
    int32_t (*get_xrun_count)(AAudioStream *) = nullptr;
    int32_t (*get_sample_rate)(AAudioStream *) = nullptr;
    int32_t (*get_channel_count)(AAudioStream *) = nullptr;
    aaudio_format_t (*get_format)(AAudioStream *) = nullptr;
    aaudio_performance_mode_t (*get_performance_mode)(AAudioStream *) = nullptr;
    aaudio_sharing_mode_t (*get_sharing_mode)(AAudioStream *) = nullptr;
    const char *(*convert_result_to_text)(aaudio_result_t) = nullptr;
};

template <typename Fn>
bool load_sym(void *handle, const char *name, Fn &out) {
    out = reinterpret_cast<Fn>(dlsym(handle, name));
    return out != nullptr;
}

const LoadedAAudioApi &load_aaudio_api() {
    static const LoadedAAudioApi kApi = [] {
        LoadedAAudioApi api;
        api.handle = dlopen("libaaudio.so", RTLD_NOW);
        if (!api.handle) {
            const char *err = dlerror();
            LOGW("audio", "dlopen(libaaudio.so) failed (%s); falling back to SDL2 audio",
                 err ? err : "unknown");
            return api;
        }

        const bool ok =
            load_sym(api.handle, "AAudio_createStreamBuilder", api.create_stream_builder) &&
            load_sym(api.handle, "AAudioStreamBuilder_delete", api.builder_delete) &&
            load_sym(api.handle, "AAudioStreamBuilder_openStream", api.builder_open_stream) &&
            load_sym(api.handle, "AAudioStreamBuilder_setDirection", api.builder_set_direction) &&
            load_sym(api.handle, "AAudioStreamBuilder_setSampleRate", api.builder_set_sample_rate) &&
            load_sym(api.handle, "AAudioStreamBuilder_setChannelCount", api.builder_set_channel_count) &&
            load_sym(api.handle, "AAudioStreamBuilder_setFormat", api.builder_set_format) &&
            load_sym(api.handle, "AAudioStreamBuilder_setSharingMode", api.builder_set_sharing_mode) &&
            load_sym(api.handle, "AAudioStreamBuilder_setPerformanceMode", api.builder_set_performance_mode) &&
            load_sym(api.handle, "AAudioStreamBuilder_setDataCallback", api.builder_set_data_callback) &&
            load_sym(api.handle, "AAudioStreamBuilder_setErrorCallback", api.builder_set_error_callback) &&
            load_sym(api.handle, "AAudioStream_close", api.close) &&
            load_sym(api.handle, "AAudioStream_requestStart", api.request_start) &&
            load_sym(api.handle, "AAudioStream_requestStop", api.request_stop) &&
            load_sym(api.handle, "AAudioStream_getFramesPerBurst", api.get_frames_per_burst) &&
            load_sym(api.handle, "AAudioStream_setBufferSizeInFrames", api.set_buffer_size_in_frames) &&
            load_sym(api.handle, "AAudioStream_getBufferSizeInFrames", api.get_buffer_size_in_frames) &&
            load_sym(api.handle, "AAudioStream_getBufferCapacityInFrames", api.get_buffer_capacity_in_frames) &&
            load_sym(api.handle, "AAudioStream_getXRunCount", api.get_xrun_count) &&
            load_sym(api.handle, "AAudioStream_getSampleRate", api.get_sample_rate) &&
            load_sym(api.handle, "AAudioStream_getChannelCount", api.get_channel_count) &&
            load_sym(api.handle, "AAudioStream_getFormat", api.get_format);

        if (!ok) {
            LOGW("audio", "Missing required libaaudio.so symbols; falling back to SDL2 audio");
            // Retain handle without unloading (Android M+ teardown safety per NDK Issue 360 / Oboe).
            void *retained = api.handle;
            api = {};
            api.handle = retained;
            return api;
        }

        // Optional API 26 diagnostic symbols.
        load_sym(api.handle, "AAudioStream_getPerformanceMode", api.get_performance_mode);
        load_sym(api.handle, "AAudioStream_getSharingMode", api.get_sharing_mode);
        load_sym(api.handle, "AAudio_convertResultToText", api.convert_result_to_text);

        // Optional API 28 usage/content-type hints (nullable; invocation gated on api_level_ >= 28).
        load_sym(api.handle, "AAudioStreamBuilder_setUsage", api.builder_set_usage);
        load_sym(api.handle, "AAudioStreamBuilder_setContentType", api.builder_set_content_type);

        api.loaded = true;
        return api;
    }();
    return kApi;
}

const char *result_to_text(const LoadedAAudioApi &api, aaudio_result_t rc) {
    if (api.convert_result_to_text) {
        const char *text = api.convert_result_to_text(rc);
        if (text) return text;
    }
    return "aaudio_error";
}

}  // namespace

AndroidAAudioSink::AndroidAAudioSink(int api_level)
    : api_level_(api_level), engine_(std::make_unique<AudioCallbackEngine>()) {}

AndroidAAudioSink::~AndroidAAudioSink() { close(); }

bool AndroidAAudioSink::eligible() const {
    if (api_level_ < kMinApiLevel || api_unavailable_) return false;
    return !recovery_.fallback_latched();
}

uint32_t AndroidAAudioSink::underrun_count() const {
    return engine_ ? engine_->underrun_count() : 0u;
}

void AndroidAAudioSink::clear_stream_state() {
    disconnect_pending_.store(false, std::memory_order_relaxed);
    pending_error_.store(0, std::memory_order_relaxed);
    device_buffer_frames_ = 0;
    last_xrun_poll_ms_ = 0;
}

void AndroidAAudioSink::stop_and_close_stream() {
    if (stream_) {
        const LoadedAAudioApi &api = load_aaudio_api();
        if (api.loaded) {
            // AAudioStream_close() waits for any active data/error callback to finish before returning.
            api.request_stop(stream_);
            api.close(stream_);
        }
        stream_ = nullptr;
    }
    clear_stream_state();
}

bool AndroidAAudioSink::open_stream(int64_t now_ms) {
    if (api_level_ < kMinApiLevel || api_unavailable_) {
        recovery_.latch_fallback();
        return false;
    }

    const LoadedAAudioApi &api = load_aaudio_api();
    if (!api.loaded) {
        api_unavailable_ = true;
        recovery_.latch_fallback();
        return false;
    }

    stop_and_close_stream();
    engine_->reset();
    tuner_.reset();

    AAudioStreamBuilder *builder = nullptr;
    aaudio_result_t rc = api.create_stream_builder(&builder);
    if (rc != AAUDIO_OK || !builder) {
        LOGW("audio", "AAudio_createStreamBuilder failed (%d: %s)", static_cast<int>(rc),
             result_to_text(api, rc));
        recovery_.on_open_failure(now_ms);
        return false;
    }

    api.builder_set_direction(builder, AAUDIO_DIRECTION_OUTPUT);
    api.builder_set_sample_rate(builder, static_cast<int32_t>(AudioCallbackEngine::kSampleRate));
    api.builder_set_channel_count(builder, static_cast<int32_t>(AudioCallbackEngine::kChannels));
    api.builder_set_format(builder, AAUDIO_FORMAT_PCM_I16);
    api.builder_set_sharing_mode(builder, AAUDIO_SHARING_MODE_SHARED);
    api.builder_set_performance_mode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    // Intentionally omit setFramesPerDataCallback() so AAudio chooses optimal lowest-latency bursts.
    if (api_level_ >= 28) {
        if (api.builder_set_usage) api.builder_set_usage(builder, AAUDIO_USAGE_GAME);
        if (api.builder_set_content_type) {
            api.builder_set_content_type(builder, AAUDIO_CONTENT_TYPE_SONIFICATION);
        }
    }
    api.builder_set_data_callback(builder, &AndroidAAudioSink::data_callback, engine_.get());
    api.builder_set_error_callback(builder, &AndroidAAudioSink::error_callback, this);

    AAudioStream *stream = nullptr;
    rc = api.builder_open_stream(builder, &stream);
    api.builder_delete(builder);
    if (rc != AAUDIO_OK || !stream) {
        LOGW("audio", "AAudioStreamBuilder_openStream failed (%d: %s)", static_cast<int>(rc),
             result_to_text(api, rc));
        recovery_.on_open_failure(now_ms);
        return false;
    }

    const int32_t rate = api.get_sample_rate(stream);
    const int32_t ch = api.get_channel_count(stream);
    const aaudio_format_t fmt = api.get_format(stream);
    if (rate != static_cast<int32_t>(AudioCallbackEngine::kSampleRate) ||
        ch != static_cast<int32_t>(AudioCallbackEngine::kChannels) ||
        fmt != AAUDIO_FORMAT_PCM_I16) {
        LOGW("audio", "AAudio format mismatch (rate=%d ch=%d fmt=%d); falling back to SDL2 audio",
             static_cast<int>(rate), static_cast<int>(ch), static_cast<int>(fmt));
        api.close(stream);
        clear_stream_state();
        recovery_.latch_fallback();
        return false;
    }

    const int32_t raw_burst = api.get_frames_per_burst(stream);
    const int32_t cap = api.get_buffer_capacity_in_frames(stream);
    const int32_t init_xruns = api.get_xrun_count(stream);
    const int32_t target_buf = tuner_.configure(raw_burst, cap, init_xruns, now_ms);
    const aaudio_result_t set_rc = api.set_buffer_size_in_frames(stream, target_buf);
    const int32_t actual_buf =
        set_rc > 0 ? static_cast<int32_t>(set_rc) : api.get_buffer_size_in_frames(stream);
    tuner_.note_actual_buffer_size(actual_buf);
    device_buffer_frames_ = actual_buf > 0 ? actual_buf : target_buf;

    rc = api.request_start(stream);
    if (rc != AAUDIO_OK) {
        LOGW("audio", "AAudioStream_requestStart failed (%d: %s)", static_cast<int>(rc),
             result_to_text(api, rc));
        api.close(stream);
        clear_stream_state();
        recovery_.on_open_failure(now_ms);
        return false;
    }

    stream_ = stream;
    last_xrun_poll_ms_ = now_ms;
    recovery_.on_open_success(now_ms);

    const int32_t perf =
        api.get_performance_mode ? static_cast<int32_t>(api.get_performance_mode(stream_)) : -1;
    const int32_t sharing =
        api.get_sharing_mode ? static_cast<int32_t>(api.get_sharing_mode(stream_)) : -1;
    LOGI("audio",
         "Android AAudio opened (48000 Hz, 2 ch, burst=%d, buf=%d/%d frames, perf=%d, sharing=%d)",
         static_cast<int>(tuner_.burst_frames()), static_cast<int>(device_buffer_frames_),
         static_cast<int>(cap), static_cast<int>(perf), static_cast<int>(sharing));
    return true;
}

void AndroidAAudioSink::poll_xrun_tuning(int64_t now_ms, FeedTimingCounter *buffer_query_timing) {
    if (!stream_) return;
    const LoadedAAudioApi &api = load_aaudio_api();
    if (!api.loaded) return;

    const int32_t xruns =
        buffer_query_timing
            ? timed_debug_call(*buffer_query_timing, [&] { return api.get_xrun_count(stream_); })
            : api.get_xrun_count(stream_);
    const int32_t next_buf = tuner_.on_xrun_sample(xruns, now_ms);
    if (next_buf <= 0) return;

    const aaudio_result_t set_rc = api.set_buffer_size_in_frames(stream_, next_buf);
    const int32_t actual =
        set_rc > 0 ? static_cast<int32_t>(set_rc) : api.get_buffer_size_in_frames(stream_);
    if (actual > 0) {
        tuner_.note_actual_buffer_size(actual);
        device_buffer_frames_ = actual;
    }
    LOGI("audio", "Android AAudio xruns=%d; tuned buffer to %d frames (requested %d)",
         static_cast<int>(xruns), static_cast<int>(device_buffer_frames_),
         static_cast<int>(next_buf));
}

AAudioPushOutcome AndroidAAudioSink::push_pcm(const int16_t *pcm, int frames_per_channel,
                                              int target_ms, int64_t now_ms,
                                              FeedTimingCounter *buffer_query_timing) {
    AAudioPushOutcome out;
    if (!pcm || frames_per_channel <= 0) {
        out.status = AAudioPushOutcome::Status::Error;
        return out;
    }

    if (disconnect_pending_.exchange(false, std::memory_order_acq_rel)) {
        if (stream_) {
            const LoadedAAudioApi &api = load_aaudio_api();
            const auto err =
                static_cast<aaudio_result_t>(pending_error_.load(std::memory_order_relaxed));
            LOGW("audio", "Android AAudio stream error (%d: %s); closing off-callback",
                 static_cast<int>(err), result_to_text(api, err));
            stop_and_close_stream();
            engine_->reset();
            if (!recovery_.on_disconnect(now_ms)) {
                LOGW("audio", "Android AAudio reopen attempts exhausted; falling back to SDL2 audio");
                out.status = AAudioPushOutcome::Status::FallbackToSdl;
                return out;
            }
        } else {
            // Discard stale flag silently when no stream is active so failed opens are not double-counted.
            pending_error_.store(0, std::memory_order_relaxed);
        }
    }

    if (!eligible()) {
        out.status = AAudioPushOutcome::Status::FallbackToSdl;
        return out;
    }

    if (!stream_) {
        if (!recovery_.can_attempt_open(now_ms)) {
            out.status = AAudioPushOutcome::Status::BackoffSkip;
            out.frames_dropped = static_cast<uint32_t>(frames_per_channel);
            return out;
        }
        if (!open_stream(now_ms)) {
            if (recovery_.fallback_latched()) {
                out.status = AAudioPushOutcome::Status::FallbackToSdl;
            } else {
                out.status = AAudioPushOutcome::Status::BackoffSkip;
                out.frames_dropped = static_cast<uint32_t>(frames_per_channel);
            }
            return out;
        }
    }

    recovery_.on_stable_playback(now_ms);
    const AudioPushResult push_res = engine_->push_pcm(pcm, frames_per_channel, target_ms);
    const uint32_t trimmed = engine_->take_trimmed_frames();

    if (now_ms - last_xrun_poll_ms_ >= kXRunPollIntervalMs) {
        last_xrun_poll_ms_ = now_ms;
        poll_xrun_tuning(now_ms, buffer_query_timing);
    }

    const uint32_t dev_frames = static_cast<uint32_t>(std::max<int32_t>(0, device_buffer_frames_));
    const uint32_t total_frames = push_res.queued_frames_after + dev_frames;

    out.status = AAudioPushOutcome::Status::Pushed;
    out.frames_pushed = push_res.frames_pushed;
    out.frames_dropped = push_res.frames_dropped + trimmed;
    out.total_queued_bytes =
        total_frames * AudioCallbackEngine::kChannels * static_cast<uint32_t>(sizeof(int16_t));
    out.has_buffer_sample = true;
    return out;
}

void AndroidAAudioSink::on_background() {
    stop_and_close_stream();
    engine_->reset();
    tuner_.reset();
    recovery_.on_background_close();
}

void AndroidAAudioSink::reset_stream() {
    stop_and_close_stream();
    engine_->reset();
    tuner_.reset();
}

void AndroidAAudioSink::close() {
    stop_and_close_stream();
    if (engine_) engine_->reset();
    tuner_.reset();
    recovery_.reset();
}

aaudio_data_callback_result_t AndroidAAudioSink::data_callback(AAudioStream * /*stream*/,
                                                               void *user_data, void *audio_data,
                                                               int32_t num_frames) {
    // Real-time thread: zero locks, allocations, logging, I/O, or AAudio lifecycle calls.
    auto *engine = static_cast<AudioCallbackEngine *>(user_data);
    if (!engine || !audio_data || num_frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    engine->render_callback(static_cast<int16_t *>(audio_data), num_frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AndroidAAudioSink::error_callback(AAudioStream * /*stream*/, void *user_data,
                                       aaudio_result_t error) {
    // NDK contract: never call close/requestStop/requestPause/waitForStateChange from errorCallback.
    auto *self = static_cast<AndroidAAudioSink *>(user_data);
    if (!self) return;
    self->pending_error_.store(static_cast<int32_t>(error), std::memory_order_relaxed);
    self->disconnect_pending_.store(true, std::memory_order_release);
}

}  // namespace xs::android

#endif  // defined(__ANDROID__)
