#if defined(__EMSCRIPTEN__)

#include "adapters/emss_media_sink.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <emscripten.h>
#include <emscripten/threading.h>

#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs::tizen {

namespace {
constexpr const char *kAudioMime = "audio/webm; codecs=\"pcm\"";
constexpr uint32_t kAudioSampleRate = 48000;

bool op_ok(samsung::wasm::OperationResult result) {
    return result == samsung::wasm::OperationResult::kSuccess;
}

// Close() refused only because a play/pause transition, Open() or an earlier Close() has not
// settled yet.
bool close_refusal_transient(samsung::wasm::OperationResult result) {
    return result == samsung::wasm::OperationResult::kPlaybackStateChangeInProgress ||
           result == samsung::wasm::OperationResult::kOpenInProgress ||
           result == samsung::wasm::OperationResult::kCloseInProgress;
}

template <typename T>
bool result_ok(const samsung::wasm::Result<T> &result) {
    return static_cast<bool>(result);
}

constexpr int kAppendTraceCalls = 3;
constexpr int kAppendTraceFailures = 5;
constexpr int kAsyncAppendErrorLogs = 5;

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Main-thread check over Emscripten's PThread.runningWorkers: returns false while any spawned
// Worker is still waiting for its browser "loaded" message (so pthread_join on the main thread
// would deadlock permanently).
bool all_emscripten_workers_loaded() {
    if (!emscripten_is_main_browser_thread()) return false;
    return EM_ASM_INT({
        var pt = (typeof PThread !== "undefined") ? PThread
               : ((typeof Module !== "undefined" && Module && Module.PThread) ? Module.PThread : null);
        if (!pt || !Array.isArray(pt.runningWorkers)) return 1;
        var running = pt.runningWorkers;
        for (var i = 0; i < running.length; i++) {
            var w = running[i];
            if (!w || w.loaded !== true || typeof w.runPthread === "function") return 0;
        }
        return 1;
    }) != 0;
}

// AppendPacketAsync validates clear packets synchronously (same result contract as AppendPacket)
// but blocks the caller for shorter periods; async failures surface via OnAppendError. If legacy
// firmware lacks it, the first failing async append latches synchronous AppendPacket and retries
// that packet. The first appends per track and the first failures are traced.
bool append_traced(samsung::wasm::ElementaryMediaTrack &track, const samsung::wasm::ElementaryMediaPacket &packet,
                   const EmssPacketTiming &timing, const char *kind, int &calls, int &failures,
                   std::atomic<bool> &use_sync, std::atomic<bool> &async_succeeded) {
    const bool trace = calls < kAppendTraceCalls;
    const int index = calls;
    if (trace) {
        ++calls;
        LOGI("video", "EMSS %s append #%d begin size=%zu key=%d pts=%.4f session=%d", kind, index,
             packet.data_size, packet.is_key_frame ? 1 : 0, timing.pts, static_cast<int>(packet.session_id));
    }
    const auto started = std::chrono::steady_clock::now();
    auto result = use_sync.load(std::memory_order_acquire) ? track.AppendPacket(packet)
                                                           : track.AppendPacketAsync(packet);
    if (!use_sync.load(std::memory_order_acquire)) {
        if (result_ok(result)) {
            async_succeeded.store(true, std::memory_order_release);
        } else {
            const auto code = result.operation_result;
            const bool unsupported = code == samsung::wasm::OperationResult::kNotSupported ||
                                     code == samsung::wasm::OperationResult::kFailed;
            if (emss_should_latch_sync_append(async_succeeded.load(std::memory_order_acquire), unsupported)) {
                if (!use_sync.exchange(true, std::memory_order_acq_rel))
                    LOGW("video", "EMSS AppendPacketAsync unavailable (result=%d), falling back to AppendPacket",
                         static_cast<int>(code));
                result = track.AppendPacket(packet);
            }
        }
    }
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    const bool ok = result_ok(result);
    if (!ok) {
        if (trace || failures < kAppendTraceFailures) {
            ++failures;
            LOGW("video", "EMSS %s append #%d failed result=%d elapsed=%.2fms session=%d", kind, index,
                 static_cast<int>(result.operation_result), ms, static_cast<int>(packet.session_id));
        }
    } else if (trace) {
        LOGI("video", "EMSS %s append #%d done result=%d elapsed=%.2fms", kind, index,
             static_cast<int>(result.operation_result), ms);
    }
    return ok;
}
}  // namespace

class EmssMediaSink::SourceListener final : public samsung::wasm::ElementaryMediaStreamSourceListener {
public:
    SourceListener(EmssMediaSink &owner, std::shared_ptr<std::atomic<bool>> alive)
        : owner_(owner), alive_(std::move(alive)) {}

    void OnSourceOpen() override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_source_open();
    }
    void OnSourceClosed() override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_source_closed();
    }
    void OnSourceDetached() override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_source_closed();
    }
    void OnPipelineError(samsung::wasm::MediaPipelineError error, const char *message) override {
        (void)error;
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_pipeline_error(message);
    }

private:
    EmssMediaSink &owner_;
    std::shared_ptr<std::atomic<bool>> alive_;
};

class EmssMediaSink::MediaListener final : public samsung::html::HTMLMediaElementListener {
public:
    MediaListener(EmssMediaSink &owner, std::shared_ptr<std::atomic<bool>> alive)
        : owner_(owner), alive_(std::move(alive)) {}

    void OnError(samsung::html::MediaError error, const char *message) override {
        (void)error;
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_pipeline_error(message);
    }

private:
    EmssMediaSink &owner_;
    std::shared_ptr<std::atomic<bool>> alive_;
};

class EmssMediaSink::TrackListener final : public samsung::wasm::ElementaryMediaTrackListener {
public:
    TrackListener(EmssMediaSink &owner, bool video, std::shared_ptr<std::atomic<bool>> alive)
        : owner_(owner), video_(video), alive_(std::move(alive)) {}

    void OnSessionIdChanged(samsung::wasm::SessionId session_id) override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_session_id_changed(video_, session_id);
    }
    void OnTrackOpen() override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_track_open(video_);
    }
    void OnTrackClosed(samsung::wasm::ElementaryMediaTrack::CloseReason reason) override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_track_closed(video_, static_cast<int>(reason));
    }
    void OnAppendError(samsung::wasm::OperationResult error) override {
        if (alive_ && alive_->load(std::memory_order_acquire)) owner_.on_append_error(video_, static_cast<int>(error));
    }

private:
    EmssMediaSink &owner_;
    bool video_;
    std::shared_ptr<std::atomic<bool>> alive_;
};

EmssMediaSink::EmssMediaSink(ports::AudioDecoderPort &audio, std::string element_id, bool supports_1440p)
    : audio_(audio),
      element_id_(std::move(element_id)),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      media_(element_id_.c_str()),
      video_limits_(emss_tizen_video_limits(supports_1440p)) {
    policy_.set_video_limits(video_limits_);
    if (!media_.IsValid()) {
        fail("xc-video element is missing or invalid");
        return;
    }
    create_source();
}

bool EmssMediaSink::create_source() {
    source_.emplace(samsung::wasm::ElementaryMediaStreamSource::Mode::kLowLatency);
    source_used_ = false;
    if (!source_->IsValid()) {
        source_.reset();
        fail("EMSS ElementaryMediaStreamSource is unavailable");
        return false;
    }
    // Cleared before the token is read: a close() rotating the token after this point sets the
    // flag again, so the pump re-attaches only when these listeners really are stale.
    listeners_stale_.store(false, std::memory_order_release);
    attach_listeners();
    if (!result_ok(media_.SetSrc(&*source_))) {
        fail("HTMLMediaElement SetSrc failed");
        return false;
    }
    return true;
}

// The SDK documents SetSrc(nullptr) as the detach path (source back to kDetached) and requires the
// source to be detached before it is destroyed, because the element keeps a raw pointer to it.
// HasSrc() guards the SDK's unconditional dereference of its previous source.
void EmssMediaSink::recycle_source() {
    if (media_.IsValid()) {
        const auto pause = media_.Pause();
        (void)pause;
        if (media_.HasSrc()) {
            const auto detach = media_.SetSrc(nullptr);
            if (!result_ok(detach))
                LOGW("video", "EMSS SetSrc(nullptr) failed: %d", static_cast<int>(detach.operation_result));
        }
    }
    source_.reset();
    attach_retry_.reset();
    // Invalidate the previous generation token before creating the next source so queued
    // JS/IPC callbacks from retired source/track listeners cannot reach the new pipeline.
    rotate_alive_token();
    create_source();
}

void EmssMediaSink::rotate_alive_token() {
    std::lock_guard<std::mutex> lock(alive_mutex_);
    if (alive_) alive_->store(false, std::memory_order_release);
    alive_ = std::make_shared<std::atomic<bool>>(true);
}

std::shared_ptr<std::atomic<bool>> EmssMediaSink::alive_token() const {
    std::lock_guard<std::mutex> lock(alive_mutex_);
    return alive_;
}

bool EmssMediaSink::is_alive_now() const {
    const auto token = alive_token();
    return token && token->load(std::memory_order_acquire);
}

void EmssMediaSink::retire_active_tracks_locked() {
    const auto retire_one = [](std::optional<samsung::wasm::ElementaryMediaTrack> &active,
                               std::vector<samsung::wasm::ElementaryMediaTrack> &retired) {
        if (!active) return;
        if (retired.size() >= kMaxRetiredTracks) {
            LOGW("video", "EMSS retired track cap (%zu) reached, dropping oldest retired track",
                 kMaxRetiredTracks);
            retired.erase(retired.begin());
        }
        retired.push_back(std::move(*active));
        active.reset();
    };
    retire_one(video_track_, retired_video_tracks_);
    retire_one(audio_track_, retired_audio_tracks_);
    tracks_added_ = false;
}

EmssMediaSink::~EmssMediaSink() {
    {
        std::lock_guard<std::mutex> lock(alive_mutex_);
        if (alive_) alive_->store(false, std::memory_order_release);
    }
    close_requested_.store(true, std::memory_order_release);
    source_open_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_source_closed();
    }
    detach_listeners();
    // The element keeps a raw pointer to source_, which is destroyed before media_.
    if (source_ && media_.IsValid() && media_.HasSrc()) {
        const auto pause = media_.Pause();
        (void)pause;
        const auto detach = media_.SetSrc(nullptr);
        (void)detach;
    }
    std::lock_guard<std::mutex> wake_lock(wake_mutex_);
    wake_ = nullptr;
}

void EmssMediaSink::attach_listeners() {
    detach_listeners();
    retire_current_listeners();
    auto token = alive_token();
    source_listener_ = std::make_shared<SourceListener>(*this, token);
    media_listener_ = std::make_shared<MediaListener>(*this, token);
    video_listener_ = std::make_shared<TrackListener>(*this, true, token);
    audio_listener_ = std::make_shared<TrackListener>(*this, false, token);
    if (media_.IsValid()) {
        const auto media_result = media_.SetListener(media_listener_.get());
        if (!result_ok(media_result)) LOGW("video", "HTMLMediaElement SetListener failed");
    }
    if (source_ && source_->IsValid()) {
        const auto source_result = source_->SetListener(source_listener_.get());
        if (!result_ok(source_result)) LOGW("video", "EMSS SetListener failed");
    }
}

void EmssMediaSink::retire_current_listeners() {
    if (source_listener_) retired_source_listeners_.push_back(std::move(source_listener_));
    if (media_listener_) retired_media_listeners_.push_back(std::move(media_listener_));
    if (video_listener_) retired_track_listeners_.push_back(std::move(video_listener_));
    if (audio_listener_) retired_track_listeners_.push_back(std::move(audio_listener_));
}

void EmssMediaSink::detach_listeners() {
    if (media_.IsValid()) {
        const auto result = media_.SetListener(nullptr);
        (void)result;
    }
    if (source_ && source_->IsValid()) {
        const auto result = source_->SetListener(nullptr);
        (void)result;
    }
    const auto detach_track = [](samsung::wasm::ElementaryMediaTrack &track) {
        if (track.IsValid()) {
            const auto result = track.SetListener(nullptr);
            (void)result;
        }
    };
    {
        std::lock_guard<std::mutex> lock(video_track_mutex_);
        if (video_track_) detach_track(*video_track_);
        for (auto &track : retired_video_tracks_) detach_track(track);
    }
    std::lock_guard<std::mutex> lock(audio_track_mutex_);
    if (audio_track_) detach_track(*audio_track_);
    for (auto &track : retired_audio_tracks_) detach_track(track);
}

void EmssMediaSink::set_wake_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(wake_mutex_);
    wake_ = std::move(cb);
}

void EmssMediaSink::notify_wake() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        cb = wake_;
    }
    if (!cb) return;
    try {
        cb();
    } catch (...) {
    }
}

void EmssMediaSink::fail(const std::string &reason) {
    const int64_t now_ms = steady_ms();
    const bool loaded = emscripten_is_main_browser_thread() && all_emscripten_workers_loaded();
    bool first = false;
    bool wake_now = false;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        first = failure_surface_.note_failure(now_ms);
        if (first) wake_now = failure_surface_.should_wake(loaded, now_ms);
    }
    if (!first) return;
    failed_.store(true, std::memory_order_release);
    failed_surface_ready_.store(wake_now, std::memory_order_release);
    LOGE("video", "EMSS sink failed: %s", reason.c_str());
    if (wake_now) {
        notify_wake();
    } else if (emscripten_is_main_browser_thread()) {
        LOGW("video", "EMSS deferring failure teardown until newly spawned workers finish loading");
    }
}

void EmssMediaSink::set_video_info(int width, int height, int fps) {
    int clamped_w = std::max(1, width);
    int clamped_h = std::max(1, height);
    if (video_limits_.max_width > 0) clamped_w = std::min(clamped_w, static_cast<int>(video_limits_.max_width));
    if (video_limits_.max_height > 0) clamped_h = std::min(clamped_h, static_cast<int>(video_limits_.max_height));
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        fallback_width_ = clamped_w;
        fallback_height_ = clamped_h;
        video_fps_ = fps > 0 ? fps : 60;
        video_info_received_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.set_video_info(clamped_w, clamped_h, fps);
    }
}

bool EmssMediaSink::supports_video_resolution(int width, int height) const {
    if (width <= 0 || height <= 0) return false;
    return emss_resolution_within_limits(static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                         0u, video_limits_);
}

void EmssMediaSink::set_audio_target_ms(int ms) {
    // EMSS manages its own low-latency audio jitter buffer; there is no writable target knob.
    (void)ms;
}

void EmssMediaSink::set_feed_epoch(uint64_t epoch) {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    policy_.set_feed_epoch(epoch);
}

void EmssMediaSink::set_background(bool bg) {
    background_.store(bg, std::memory_order_release);
    if (bg) {
        std::lock_guard<std::mutex> lock(config_mutex_);
        pending_open_ = false;
        reopen_requested_ = false;
    }
    std::lock_guard<std::mutex> lock(policy_mutex_);
    if (bg) policy_.cancel_pending_reopen();
    policy_.set_background(bg);
}

void EmssMediaSink::set_display_area(int x, int y, int w, int h) {
    const int aspect = aspect_ratio_.load(std::memory_order_acquire);
    MAIN_THREAD_ASYNC_EM_ASM({
        if (typeof window !== "undefined" && typeof window.xcSetVideoRect === "function")
            window.xcSetVideoRect($0, $1, $2, $3, $4);
    }, x, y, w, h, aspect);
    pip_failed_.store(false, std::memory_order_relaxed);
}

void EmssMediaSink::set_aspect_ratio(int mode) {
    const int clamped = emss_normalize_aspect_mode(mode);
    aspect_ratio_.store(clamped, std::memory_order_release);
    MAIN_THREAD_ASYNC_EM_ASM({
        if (typeof window !== "undefined" && typeof window.xcSetVideoAspect === "function")
            window.xcSetVideoAspect($0);
    }, clamped);
}

bool EmssMediaSink::take_pip_failure() { return pip_failed_.exchange(false); }

bool EmssMediaSink::take_keyframe_request() {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.take_keyframe_request();
}

bool EmssMediaSink::failed() const {
    if (!failed_.load(std::memory_order_acquire)) return false;
    if (!emscripten_is_main_browser_thread()) {
        return failed_surface_ready_.load(std::memory_order_acquire);
    }
    const bool loaded = all_emscripten_workers_loaded();
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return failure_surface_.can_surface(loaded, steady_ms());
}

uint64_t EmssMediaSink::fed() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_fed();
}

uint64_t EmssMediaSink::errors() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_errors();
}

uint64_t EmssMediaSink::audio_feed_errors() const { return audio_feed_errors_.load(std::memory_order_relaxed); }

uint64_t EmssMediaSink::audio_dropped() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    uint64_t total = policy_.audio_dropped_samples();
    EmssMediaSinkPolicy::add_bounded(total, audio_dropped_not_ready_);
    return total;
}

uint64_t EmssMediaSink::audio_decoded() const { return audio_.decoded(); }
uint64_t EmssMediaSink::audio_concealed() const { return audio_.concealed(); }
uint64_t EmssMediaSink::audio_decode_errors() const { return audio_.errors(); }

double EmssMediaSink::audio_feed_rate() const {
    const int64_t start = audio_start_us_.load(std::memory_order_acquire);
    if (start <= 0) return 0.0;
    const int64_t now = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    const double dt = static_cast<double>(now - start) / 1e6;
    return dt > 0 ? static_cast<double>(audio_fed_wall_.load(std::memory_order_relaxed)) / dt : 0.0;
}

std::pair<unsigned, unsigned> EmssMediaSink::take_buffer_range() { return {0, 0}; }

std::string EmssMediaSink::video_backend() const { return "emss-low-latency"; }

bool EmssMediaSink::video_flowing() const {
    if (!source_open_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_fed() > 0;
}

void EmssMediaSink::drop_not_ready(int samples) {
    if (samples <= 0) return;
    std::lock_guard<std::mutex> lock(policy_mutex_);
    EmssMediaSinkPolicy::add_bounded(audio_dropped_not_ready_, static_cast<uint64_t>(samples));
}

void EmssMediaSink::close() {
    close_requested_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        video_info_received_ = false;
        pending_open_ = false;
        reopen_requested_ = false;
        cached_sps_width_ = 0;
        cached_sps_height_ = 0;
        cached_sps_level_idc_ = 0;
        pending_open_width_ = 0;
        pending_open_height_ = 0;
        pending_open_level_idc_ = 0;
    }
    bool rotated = false;
    {
        std::lock_guard<std::mutex> lock(alive_mutex_);
        if (!closing_.load(std::memory_order_acquire)) {
            if (alive_) alive_->store(false, std::memory_order_release);
            alive_ = std::make_shared<std::atomic<bool>>(true);
            rotated = true;
        }
    }
    if (rotated) listeners_stale_.store(true, std::memory_order_release);
    source_open_.store(false, std::memory_order_release);
    background_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> video_lock(video_track_mutex_);
        std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
        retire_active_tracks_locked();
        audio_.reset();
        video_append_trace_ = {};
        audio_append_trace_ = {};
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        policy_.reset();
        failure_surface_.reset();
        audio_dropped_not_ready_ = 0;
    }
    failed_.store(false, std::memory_order_release);
    failed_surface_ready_.store(false, std::memory_order_release);
    video_session_id_.store(samsung::wasm::kIgnoreSessionId, std::memory_order_release);
    audio_session_id_.store(samsung::wasm::kIgnoreSessionId, std::memory_order_release);
    audio_feed_errors_.store(0, std::memory_order_release);
    video_append_error_logs_.store(0, std::memory_order_relaxed);
    audio_append_error_logs_.store(0, std::memory_order_relaxed);
    reopen_suppressed_logs_.store(0, std::memory_order_relaxed);
    unsupported_res_logs_.store(0, std::memory_order_relaxed);
    audio_fed_wall_.store(0, std::memory_order_release);
    audio_start_us_.store(0, std::memory_order_release);
    video_feed_timing_.reset();
    audio_feed_timing_.reset();
    audio_buffer_query_timing_.reset();
    if (emscripten_is_main_browser_thread()) {
        detach_listeners();
        detach_pending_.store(false, std::memory_order_release);
    } else {
        detach_pending_.store(true, std::memory_order_release);
    }
}

void EmssMediaSink::remove_retired_tracks(bool detach_from_source) {
    std::vector<samsung::wasm::ElementaryMediaTrack> video;
    std::vector<samsung::wasm::ElementaryMediaTrack> audio;
    {
        std::lock_guard<std::mutex> lock(video_track_mutex_);
        video.swap(retired_video_tracks_);
    }
    {
        std::lock_guard<std::mutex> lock(audio_track_mutex_);
        audio.swap(retired_audio_tracks_);
    }
    const auto remove_all = [this, detach_from_source](std::vector<samsung::wasm::ElementaryMediaTrack> &tracks) {
        for (auto &track : tracks) {
            if (!track.IsValid()) continue;
            const auto detach_result = track.SetListener(nullptr);
            (void)detach_result;
            if (!detach_from_source || !source_ || !source_->IsValid()) continue;
            const auto result = source_->RemoveTrack(track);
            if (!result_ok(result)) {
                LOGW("video", "EMSS RemoveTrack failed: %d", static_cast<int>(result.operation_result));
            }
        }
    };
    remove_all(video);
    remove_all(audio);
}

// Runs on the main thread. Pause-before-Close protects legacy Tizen 5.5 from completion 21
// (kFailed); transient refusals retry on later pumps within EmssCloseRetry::kWindowMs.
void EmssMediaSink::begin_close_on_main_thread(bool for_reopen) {
    std::shared_ptr<std::atomic<bool>> token;
    {
        std::lock_guard<std::mutex> lock(alive_mutex_);
        if (closing_.load(std::memory_order_acquire)) return;
        closing_.store(true, std::memory_order_release);
        reopen_closing_.store(for_reopen, std::memory_order_release);
        token = alive_;
    }
    source_open_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_source_closed();
    }
    detach_listeners();
    const auto pause_result = media_.Pause();
    if (!result_ok(pause_result))
        LOGW("video", "EMSS media Pause failed: %d", static_cast<int>(pause_result.operation_result));
    auto close_result = source_ ? source_->Close([this, token](samsung::wasm::OperationResult result) {
        if (!token || !token->load(std::memory_order_acquire)) return;
        finish_close(result);
    }) : samsung::wasm::Result<void>{samsung::wasm::OperationResult::kInvalidState};
    if (!result_ok(close_result)) {
        const auto code = close_result.operation_result;
        if (close_refusal_transient(code) && close_retry_.should_retry(steady_ms())) {
            if (for_reopen) reopen_close_retried_ = true;
            reopen_closing_.store(false, std::memory_order_release);
            closing_.store(false, std::memory_order_release);
            return;
        }
        LOGW("video", "EMSS Close request failed: %d", static_cast<int>(code));
        finish_close(code);
    }
}

// Runs on the main thread. closing_ stays set until the source is recycled so pump() cannot add
// tracks to, or open, the old source while it is being replaced.
void EmssMediaSink::finish_close(samsung::wasm::OperationResult result) {
    if (!op_ok(result)) LOGW("video", "EMSS Close completion %d", static_cast<int>(result));
    const bool was_reopen = reopen_closing_.exchange(false, std::memory_order_acq_rel);
    const bool full_close = close_requested_.load(std::memory_order_acquire);
    bool continue_reopen = false;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        if (was_reopen && reopen_requested_ && !full_close && !background_.load(std::memory_order_acquire)) {
            continue_reopen = true;
            pending_open_ = true;
        }
        reopen_requested_ = false;
    }
    source_open_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> video_lock(video_track_mutex_);
        std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
        retire_active_tracks_locked();
        video_append_trace_ = {};
        audio_append_trace_ = {};
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        if (full_close) {
            policy_.note_source_closed();
        } else {
            policy_.note_source_recycled();
        }
    }
    video_session_id_.store(samsung::wasm::kIgnoreSessionId, std::memory_order_release);
    audio_session_id_.store(samsung::wasm::kIgnoreSessionId, std::memory_order_release);
    // A source that failed to close is not in kClosed, so RemoveTrack would be refused; it is
    // destroyed below anyway.
    remove_retired_tracks(op_ok(result));
    recycle_source();
    close_retry_.reset();
    reopen_close_retried_ = false;
    if (full_close) detach_pending_.store(false, std::memory_order_release);
    pipeline_started_.store(false, std::memory_order_release);
    closing_.store(false, std::memory_order_release);
    if (full_close) close_requested_.store(false, std::memory_order_release);
    if (continue_reopen) notify_wake();
}

void EmssMediaSink::on_source_open() {
    const auto token = alive_token();
    if (!token || !token->load(std::memory_order_acquire)) return;
    if (close_requested_.load(std::memory_order_acquire) || closing_.load(std::memory_order_acquire) ||
        failed_.load(std::memory_order_acquire))
        return;
    sync_track_state();
    bool newly_open = false;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        newly_open = policy_.note_source_open(steady_ms());
    }
    if (!newly_open) return;
    source_open_.store(true, std::memory_order_release);
    if (close_requested_.load(std::memory_order_acquire) || closing_.load(std::memory_order_acquire) ||
        !token->load(std::memory_order_acquire))
        return;
    LOGI("video", "EMSS source open");
    const auto play_result = media_.Play([token](samsung::wasm::OperationResult result) {
        if (!token || !token->load(std::memory_order_acquire)) return;
        if (!op_ok(result)) LOGW("video", "EMSS media Play completion %d", static_cast<int>(result));
    });
    if (!result_ok(play_result)) LOGW("video", "EMSS media Play request failed");
}

void EmssMediaSink::on_source_closed() {
    if (!is_alive_now()) return;
    source_open_.store(false, std::memory_order_release);
    if (!closing_.load(std::memory_order_acquire)) {
        pipeline_started_.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_source_closed();
    }
}

void EmssMediaSink::on_pipeline_error(const char *message) {
    if (!is_alive_now()) return;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_video_error();
    }
    fail(message && *message ? message : "EMSS pipeline error");
}

// Legacy Tizen 5.5 EMSS may mark tracks open before our listener sees OnTrackOpen, so the source
// open callback also reads IsOpen() directly.
void EmssMediaSink::sync_track_state() {
    bool video_open = false;
    bool audio_open = false;
    const auto sync_one = [](std::optional<samsung::wasm::ElementaryMediaTrack> &track,
                             std::atomic<int32_t> &session_id, bool &open) {
        if (!track) return;
        const auto created = track->GetSessionId();
        if (result_ok(created)) session_id.store(*created, std::memory_order_release);
        const auto is_open = track->IsOpen();
        open = result_ok(is_open) && *is_open;
    };
    {
        std::lock_guard<std::mutex> lock(video_track_mutex_);
        sync_one(video_track_, video_session_id_, video_open);
    }
    {
        std::lock_guard<std::mutex> lock(audio_track_mutex_);
        sync_one(audio_track_, audio_session_id_, audio_open);
    }
    LOGI("video", "EMSS track state video_open=%d audio_open=%d video_session=%d audio_session=%d",
         video_open ? 1 : 0, audio_open ? 1 : 0, static_cast<int>(video_session_id_.load(std::memory_order_acquire)),
         static_cast<int>(audio_session_id_.load(std::memory_order_acquire)));
    std::lock_guard<std::mutex> lock(policy_mutex_);
    if (video_open) policy_.note_video_track_open();
    if (audio_open) policy_.note_audio_track_open();
}

bool EmssMediaSink::callbacks_accepted() const {
    return is_alive_now() && !close_requested_.load(std::memory_order_acquire) &&
           !closing_.load(std::memory_order_acquire) && !failed_.load(std::memory_order_acquire);
}

void EmssMediaSink::log_track_open_fallback(const EmssTrackFallback &fallback) {
    if (fallback.video)
        LOGW("video", "EMSS video track never reported open after %lldms, treating as open",
             static_cast<long long>(EmssMediaSinkPolicy::kTrackOpenFallbackMs));
    if (fallback.audio)
        LOGW("video", "EMSS audio track never reported open after %lldms, treating as open",
             static_cast<long long>(EmssMediaSinkPolicy::kTrackOpenFallbackMs));
}

void EmssMediaSink::on_track_open(bool video) {
    if (!callbacks_accepted()) return;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        if (video) {
            policy_.note_video_track_open();
        } else {
            policy_.note_audio_track_open();
        }
    }
    LOGI("video", "EMSS %s track open", video ? "video" : "audio");
}

void EmssMediaSink::on_track_closed(bool video, int reason) {
    if (!callbacks_accepted()) return;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        if (video) {
            policy_.note_video_track_closed();
        } else {
            policy_.note_audio_track_closed();
        }
    }
    LOGW("video", "EMSS %s track closed reason=%d", video ? "video" : "audio", reason);
}

void EmssMediaSink::on_append_error(bool video, int error) {
    if (!callbacks_accepted()) return;
    auto &logs = video ? video_append_error_logs_ : audio_append_error_logs_;
    if (logs.fetch_add(1, std::memory_order_relaxed) < kAsyncAppendErrorLogs)
        LOGW("video", "EMSS %s async append error=%d", video ? "video" : "audio", error);
    if (video) {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_video_error();
    } else {
        audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
    }
}

void EmssMediaSink::on_session_id_changed(bool video, int32_t session_id) {
    if (!callbacks_accepted()) return;
    if (video) {
        video_session_id_.store(session_id, std::memory_order_release);
    } else {
        audio_session_id_.store(session_id, std::memory_order_release);
    }
}

void EmssMediaSink::pump() {
    if (close_requested_.load(std::memory_order_acquire)) {
        if (detach_pending_.exchange(false, std::memory_order_acq_rel)) detach_listeners();
        if (closing_.load(std::memory_order_acquire)) return;
        if (pipeline_started_.load(std::memory_order_acquire)) {
            begin_close_on_main_thread(false);
            return;
        }
        close_requested_.store(false, std::memory_order_release);
        reopen_close_retried_ = false;
        attach_retry_.reset();
        detach_listeners();
        {
            std::lock_guard<std::mutex> video_lock(video_track_mutex_);
            std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
            retire_active_tracks_locked();
        }
        remove_retired_tracks();
        if (source_used_) recycle_source();
        return;
    }
    if (failed_.load(std::memory_order_acquire)) {
        const bool loaded = all_emscripten_workers_loaded();
        bool can_surface = false;
        bool wake_now = false;
        {
            std::lock_guard<std::mutex> lock(policy_mutex_);
            const int64_t now_ms = steady_ms();
            can_surface = failure_surface_.can_surface(loaded, now_ms);
            wake_now = failure_surface_.should_wake(loaded, now_ms);
        }
        failed_surface_ready_.store(can_surface, std::memory_order_release);
        if (wake_now) notify_wake();
        return;
    }
    if (closing_.load(std::memory_order_acquire)) return;

    bool want_reopen = false;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        want_reopen = reopen_requested_;
    }
    if (want_reopen || reopen_close_retried_) {
        if (!reopen_close_retried_ && background_.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                reopen_requested_ = false;
                pending_open_ = false;
            }
            std::lock_guard<std::mutex> lock(policy_mutex_);
            policy_.cancel_pending_reopen();
            return;
        }
        if (pipeline_started_.load(std::memory_order_acquire)) {
            begin_close_on_main_thread(true);
            return;
        }
        // Source already closed asynchronously before pump() ran: recycle and open cleanly.
        reopen_close_retried_ = false;
        detach_listeners();
        {
            std::lock_guard<std::mutex> video_lock(video_track_mutex_);
            std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
            retire_active_tracks_locked();
            video_append_trace_ = {};
            audio_append_trace_ = {};
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.note_source_recycled();
        }
        video_session_id_.store(samsung::wasm::kIgnoreSessionId, std::memory_order_release);
        audio_session_id_.store(samsung::wasm::kIgnoreSessionId, std::memory_order_release);
        remove_retired_tracks();
        if (source_used_) {
            recycle_source();
        } else {
            rotate_alive_token();
            listeners_stale_.store(true, std::memory_order_release);
        }
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            if (reopen_requested_ && !background_.load(std::memory_order_acquire) &&
                !close_requested_.load(std::memory_order_acquire)) {
                pending_open_ = true;
            }
            reopen_requested_ = false;
        }
    }

    if (pipeline_started_.load(std::memory_order_acquire)) return;
    if (background_.load(std::memory_order_acquire)) return;

    uint32_t width = 0, height = 0;
    uint8_t level_idc = 0;
    int fps = 60;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        if (!pending_open_ || !video_info_received_) return;
        width = pending_open_width_;
        height = pending_open_height_;
        level_idc = pending_open_level_idc_;
        fps = video_fps_;
    }
    if (width == 0 || height == 0) return;
    if (!is_alive_now()) return;
    if (!source_ && !create_source()) return;

    bool has_active_tracks = false;
    bool has_retired_tracks = false;
    {
        std::lock_guard<std::mutex> video_lock(video_track_mutex_);
        std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
        has_active_tracks = video_track_.has_value() || audio_track_.has_value();
        has_retired_tracks = !retired_video_tracks_.empty() || !retired_audio_tracks_.empty();
    }
    if (has_retired_tracks) remove_retired_tracks();
    if (listeners_stale_.exchange(false, std::memory_order_acq_rel)) attach_listeners();
    if (!source_listener_ || !media_listener_ || !video_listener_ || !audio_listener_) attach_listeners();

    if (!has_active_tracks) {
        const auto ready_state = source_->GetReadyState();
        if (result_ok(ready_state) &&
            *ready_state == samsung::wasm::ElementaryMediaStreamSource::ReadyState::kDetached) {
            if (attach_retry_.should_retry(steady_ms())) return;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                pending_open_ = false;
            }
            fail("EMSS source remained detached after SetSrc");
            return;
        }
        const char *video_mime = emss_video_mime_for_stream(width, height, level_idc, video_limits_);
        LOGI("video", "EMSS AddTrack video %ux%u@%d level=%u mime=%s", width, height, std::max(1, fps),
             static_cast<unsigned>(level_idc), video_mime);
        samsung::wasm::ElementaryVideoTrackConfig video_config(
            video_mime, std::vector<uint8_t>{}, width, height, static_cast<uint32_t>(std::max(1, fps)), 1);
        auto video_result = source_->AddTrack(video_config);
        if (!result_ok(video_result)) {
            if (video_result.operation_result == samsung::wasm::OperationResult::kSourceNotAttached &&
                attach_retry_.should_retry(steady_ms())) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                pending_open_ = false;
            }
            fail("EMSS AddTrack(video) failed: " + std::to_string(static_cast<int>(video_result.operation_result)));
            return;
        }
        attach_retry_.reset();
        samsung::wasm::ElementaryAudioTrackConfig audio_config(
            kAudioMime, std::vector<uint8_t>{}, samsung::wasm::SampleFormat::kS16,
            samsung::wasm::ChannelLayout::kStereo, kAudioSampleRate);
        auto audio_result = source_->AddTrack(audio_config);
        if (!result_ok(audio_result)) {
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                pending_open_ = false;
            }
            fail("EMSS AddTrack(audio) failed: " + std::to_string(static_cast<int>(audio_result.operation_result)));
            return;
        }
        std::optional<samsung::wasm::ElementaryMediaTrack> new_video;
        std::optional<samsung::wasm::ElementaryMediaTrack> new_audio;
        new_video.emplace(std::move(*video_result));
        new_audio.emplace(std::move(*audio_result));
        const auto video_listener_result = new_video->SetListener(video_listener_.get());
        const auto audio_listener_result = new_audio->SetListener(audio_listener_.get());
        if (!result_ok(video_listener_result) || !result_ok(audio_listener_result)) {
            fail("EMSS track listener registration failed");
            return;
        }
        std::lock_guard<std::mutex> video_lock(video_track_mutex_);
        std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
        video_track_ = std::move(new_video);
        audio_track_ = std::move(new_audio);
        tracks_added_ = true;
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        policy_.note_video_track_configured(static_cast<int>(width), static_cast<int>(height), std::max(1, fps));
    }

    if (close_requested_.load(std::memory_order_acquire)) return;
    pipeline_started_.store(true, std::memory_order_release);
    {
        // Clear pending_open_ only after pipeline_started_ is visible so a racing IDR cannot
        // re-arm a dangling pending_open_ while AddTrack/Open is in flight.
        std::lock_guard<std::mutex> lock(config_mutex_);
        pending_open_ = false;
    }
    auto token = alive_token();
    if (!token || !token->load(std::memory_order_acquire)) {
        pipeline_started_.store(false, std::memory_order_release);
        return;
    }
    source_used_ = true;
    const auto open_result = source_->Open([this, token](samsung::wasm::OperationResult result) {
        if (!token || !token->load(std::memory_order_acquire)) return;
        if (!op_ok(result)) {
            pipeline_started_.store(false, std::memory_order_release);
            fail("EMSS Open completion " + std::to_string(static_cast<int>(result)));
            return;
        }
        on_source_open();
    });
    if (!result_ok(open_result)) {
        pipeline_started_.store(false, std::memory_order_release);
        fail("EMSS Open request failed: " + std::to_string(static_cast<int>(open_result.operation_result)));
    }
}

bool EmssMediaSink::append_video_locked(const std::byte *data, size_t size, bool keyframe,
                                        const EmssPacketTiming &timing,
                                        const EmssPacketDimensions &dimensions) {
    if (!video_track_ || !video_track_->IsValid()) return false;
    const int32_t session_id = video_session_id_.load(std::memory_order_acquire);
    samsung::wasm::ElementaryMediaPacket packet{};
    packet.pts = samsung::wasm::Seconds(timing.pts);
    packet.dts = samsung::wasm::Seconds(timing.dts);
    packet.duration = samsung::wasm::Seconds(timing.duration);
    packet.is_key_frame = keyframe;
    packet.data_size = size;
    packet.data = data;
    packet.width = dimensions.width;
    packet.height = dimensions.height;
    packet.framerate_num = dimensions.framerate_num;
    packet.framerate_den = dimensions.framerate_den;
    packet.session_id = session_id;
    return append_traced(*video_track_, packet, timing, "video", video_append_trace_.calls,
                         video_append_trace_.failures, use_sync_append_, async_append_succeeded_);
}

bool EmssMediaSink::append_audio_locked(const int16_t *pcm, int samples, const EmssPacketTiming &timing) {
    if (!audio_track_ || !audio_track_->IsValid() || samples <= 0) return false;
    const int32_t session_id = audio_session_id_.load(std::memory_order_acquire);
    samsung::wasm::ElementaryMediaPacket packet{};
    packet.pts = samsung::wasm::Seconds(timing.pts);
    packet.dts = samsung::wasm::Seconds(timing.dts);
    packet.duration = samsung::wasm::Seconds(timing.duration);
    packet.is_key_frame = EmssMediaSinkPolicy::kPcmPacketIsKeyFrame;
    packet.data_size = static_cast<size_t>(samples) * ports::AudioDecoderPort::kChannels * sizeof(int16_t);
    packet.data = pcm;
    packet.session_id = session_id;
    return append_traced(*audio_track_, packet, timing, "audio", audio_append_trace_.calls,
                         audio_append_trace_.failures, use_sync_append_, async_append_succeeded_);
}

bool EmssMediaSink::video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t rtp_ts,
                                uint64_t feed_epoch) {
    if (failed_.load(std::memory_order_acquire)) return false;
    const auto token = alive_token();
    if (!token || !token->load(std::memory_order_acquire)) return false;
    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    uint8_t frame_level_idc = 0;
    // Inspect incoming IDR SPS (and pre-open non-IDR packets in case SPS/PPS arrives in a
    // separate access unit before the first IDR) so deferred AddTrack/Open latches the real
    // stream dimensions and H.264 level from the very first keyframe.
    const bool pre_open = !source_open_.load(std::memory_order_acquire);
    if ((keyframe || pre_open) && data && size > 0 && !background_.load(std::memory_order_acquire)) {
        const H264AccessUnitInfo info =
            inspect_h264_access_unit(reinterpret_cast<const uint8_t *>(data), size);
        if (info.width > 0 && info.height > 0) {
            frame_width = info.width;
            frame_height = info.height;
            frame_level_idc = info.level_idc;
        }
    }
    uint32_t target_fps = 0;
    bool video_info_ready = false;
    bool open_armed = false;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        if (frame_width > 0 && frame_height > 0) {
            cached_sps_width_ = frame_width;
            cached_sps_height_ = frame_height;
            cached_sps_level_idc_ = frame_level_idc;
        }
        target_fps = video_fps_ > 0 ? static_cast<uint32_t>(video_fps_) : 0u;
        video_info_ready = video_info_received_;
        open_armed = pending_open_ || reopen_requested_;
    }
    EmssVideoOffer offer;
    EmssTrackFallback fallback;
    uint64_t not_open_drops = 0;
    bool source_open = false;
    bool track_open = false;
    bool epoch_ok = false;
    bool schedule_reopen = false;
    bool unsupported_res_escalate = false;
    uint32_t reopen_w = 0;
    uint32_t reopen_h = 0;
    uint8_t reopen_level = 0;
    uint32_t prev_max_w = 0;
    uint32_t prev_max_h = 0;
    int reopen_count = 0;
    const int64_t now_ms = steady_ms();
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        epoch_ok = policy_.feed_epoch_current(feed_epoch) && !policy_.background();
        fallback = policy_.poll_track_open_fallback(now_ms);
        offer = policy_.offer_video(feed_epoch, keyframe, rtp_ts, frame_width, frame_height,
                                    target_fps, frame_level_idc);
        if (offer.decision == EmssVideoDecision::DropNotOpen) {
            not_open_drops = policy_.video_dropped_not_open();
            source_open = policy_.source_open();
            track_open = policy_.video_track_open();
            if (epoch_ok && !keyframe && video_info_ready && !open_armed &&
                !pipeline_started_.load(std::memory_order_acquire) &&
                !closing_.load(std::memory_order_acquire) &&
                !close_requested_.load(std::memory_order_acquire)) {
                policy_.note_awaiting_initial_idr();
            }
        } else if (offer.decision == EmssVideoDecision::ReopenTrack) {
            prev_max_w = policy_.track_max_width();
            prev_max_h = policy_.track_max_height();
            schedule_reopen = policy_.try_schedule_reopen(frame_width, frame_height, frame_level_idc,
                                                          now_ms, reopen_w, reopen_h, reopen_level);
            reopen_count = policy_.reopen_count();
        } else if (offer.decision == EmssVideoDecision::DropUnsupportedResolution && keyframe) {
            unsupported_res_escalate = policy_.note_unsupported_resolution_idr(now_ms);
        }
    }
    log_track_open_fallback(fallback);
    if (offer.decision == EmssVideoDecision::DropUnsupportedResolution) {
        if (unsupported_res_logs_.fetch_add(1, std::memory_order_relaxed) < kAsyncAppendErrorLogs) {
            LOGW("video",
                 "EMSS incoming %ux%u level=%u exceeds TV %ux%u L%u.%u limit; dropping frame and requesting keyframe",
                 frame_width, frame_height, static_cast<unsigned>(frame_level_idc),
                 video_limits_.max_width, video_limits_.max_height,
                 static_cast<unsigned>(video_limits_.max_level_idc / 10u),
                 static_cast<unsigned>(video_limits_.max_level_idc % 10u));
        }
        if (unsupported_res_escalate) {
            fail("Incoming video resolution exceeds this TV's 1080p H.264 L4.2 hardware limit. "
                 "Try setting Video quality to 720p in Settings.");
        }
        return false;
    }
    if (offer.decision == EmssVideoDecision::DropNotOpen && epoch_ok && keyframe && video_info_ready &&
        !pipeline_started_.load(std::memory_order_acquire) &&
        !closing_.load(std::memory_order_acquire) &&
        !close_requested_.load(std::memory_order_acquire) &&
        !background_.load(std::memory_order_acquire)) {
        bool armed_open = false;
        bool pre_open_unsupported = false;
        uint32_t latched_w = 0;
        uint32_t latched_h = 0;
        uint8_t latched_level = 0;
        const char *source_label = "fallback";
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            if (video_info_received_ && !pending_open_ && !reopen_requested_ &&
                !background_.load(std::memory_order_acquire) &&
                !close_requested_.load(std::memory_order_acquire)) {
                const bool have_inline_sps = frame_width > 0 && frame_height > 0;
                const bool have_cached_sps = !have_inline_sps && cached_sps_width_ > 0 && cached_sps_height_ > 0;
                if (have_inline_sps) {
                    latched_w = frame_width;
                    latched_h = frame_height;
                    latched_level = frame_level_idc;
                    source_label = "sps";
                } else if (have_cached_sps) {
                    latched_w = cached_sps_width_;
                    latched_h = cached_sps_height_;
                    latched_level = cached_sps_level_idc_;
                    source_label = "cached-sps";
                } else {
                    latched_w = static_cast<uint32_t>(fallback_width_);
                    latched_h = static_cast<uint32_t>(fallback_height_);
                    latched_level = 0u;
                    source_label = "fallback";
                }
                if ((have_inline_sps || have_cached_sps) &&
                    !emss_resolution_within_limits(latched_w, latched_h, latched_level, video_limits_)) {
                    pre_open_unsupported = true;
                } else {
                    latched_level = emss_inferred_level_idc(latched_w, latched_h, latched_level, video_limits_);
                    pending_open_width_ = latched_w;
                    pending_open_height_ = latched_h;
                    pending_open_level_idc_ = latched_level;
                    pending_open_ = true;
                    armed_open = true;
                }
            }
        }
        if (pre_open_unsupported) {
            bool escalate = false;
            {
                std::lock_guard<std::mutex> lock(policy_mutex_);
                policy_.note_awaiting_initial_idr();
                escalate = policy_.note_unsupported_resolution_idr(now_ms);
            }
            if (unsupported_res_logs_.fetch_add(1, std::memory_order_relaxed) < kAsyncAppendErrorLogs) {
                LOGW("video",
                     "EMSS pre-open IDR %ux%u level=%u (%s) exceeds TV %ux%u L%u.%u limit; requesting keyframe",
                     latched_w, latched_h, static_cast<unsigned>(latched_level), source_label,
                     video_limits_.max_width, video_limits_.max_height,
                     static_cast<unsigned>(video_limits_.max_level_idc / 10u),
                     static_cast<unsigned>(video_limits_.max_level_idc % 10u));
            }
            if (escalate) {
                fail("Incoming video resolution exceeds this TV's 1080p H.264 L4.2 hardware limit. "
                     "Try setting Video quality to 720p in Settings.");
            }
            return false;
        }
        if (armed_open) {
            {
                std::lock_guard<std::mutex> lock(policy_mutex_);
                policy_.clear_unsupported_resolution_streak();
            }
            LOGI("video", "EMSS deferred open armed from first IDR: %ux%u level=%u source=%s mime=%s",
                 latched_w, latched_h, static_cast<unsigned>(latched_level), source_label,
                 emss_video_mime_for_stream(latched_w, latched_h, latched_level, video_limits_));
            notify_wake();
            return false;
        }
    }
    if (offer.decision == EmssVideoDecision::ReopenTrack) {
        if (schedule_reopen) {
            bool armed_reopen = false;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                if (video_info_received_ && !background_.load(std::memory_order_acquire) &&
                    !close_requested_.load(std::memory_order_acquire)) {
                    pending_open_width_ = reopen_w;
                    pending_open_height_ = reopen_h;
                    pending_open_level_idc_ = reopen_level;
                    reopen_requested_ = true;
                    armed_reopen = true;
                }
            }
            if (armed_reopen) {
                LOGW("video",
                     "EMSS upward resolution jump %ux%u exceeds track max %ux%u; reopening track %ux%u level=%u mime=%s (reopen %d/%d)",
                     frame_width, frame_height, prev_max_w, prev_max_h, reopen_w, reopen_h,
                     static_cast<unsigned>(reopen_level),
                     emss_video_mime_for_stream(reopen_w, reopen_h, reopen_level, video_limits_),
                     reopen_count, EmssMediaSinkPolicy::kMaxTrackReopens);
                notify_wake();
            } else {
                std::lock_guard<std::mutex> lock(policy_mutex_);
                policy_.cancel_pending_reopen();
            }
        } else if (reopen_suppressed_logs_.fetch_add(1, std::memory_order_relaxed) < kAsyncAppendErrorLogs) {
            LOGW("video",
                 "EMSS upward resolution jump %ux%u exceeds track max %ux%u; reopen throttled or capped (%d/%d)",
                 frame_width, frame_height, prev_max_w, prev_max_h, reopen_count,
                 EmssMediaSinkPolicy::kMaxTrackReopens);
        }
        return false;
    }
    // Only appended frames count as delivered: Stream drains keyframe requests on false.
    if (!emss_video_accepted(offer.decision)) {
        if (not_open_drops == 1 || not_open_drops == 120 || not_open_drops == 1200)
            LOGW("video", "EMSS video dropped, not open (drops=%llu source_open=%d video_track_open=%d)",
                 static_cast<unsigned long long>(not_open_drops), source_open ? 1 : 0, track_open ? 1 : 0);
        return false;
    }
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(video_track_mutex_);
        if (!token->load(std::memory_order_acquire) || !source_open_.load(std::memory_order_acquire))
            return false;
        {
            // A close racing this append is not an error: no error count, no keyframe request.
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            if (!policy_.video_ready()) return false;
        }
        ok = timed_debug_call(video_feed_timing_, [&] {
            return append_video_locked(data, size, keyframe, offer.timing, offer.dimensions);
        });
        if (!token->load(std::memory_order_acquire)) return false;
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        if (!policy_.video_ready()) return false;
        if (ok) {
            if (policy_.feed_epoch_current(feed_epoch) && !policy_.background()) {
                policy_.note_video_fed(rtp_ts, offer.timing, offer.dimensions);
            }
        } else {
            policy_.note_video_error();
        }
    }
    if (ok && (offer.dimensions.width != 0 || offer.dimensions.height != 0 ||
               offer.dimensions.framerate_num != 0)) {
        LOGI("video", "EMSS dynamic video config stamped %ux%u fps=%u/%u", offer.dimensions.width,
             offer.dimensions.height, offer.dimensions.framerate_num, offer.dimensions.framerate_den);
    }
    return ok;
}

bool EmssMediaSink::audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts, uint64_t feed_epoch) {
    if (failed_.load(std::memory_order_acquire)) return false;
    const auto token = alive_token();
    if (!token || !token->load(std::memory_order_acquire)) return false;
    bool accepted = true;
    bool appended = false;
    std::lock_guard<std::mutex> audio_lock(audio_track_mutex_);
    if (!token->load(std::memory_order_acquire)) return false;
    bool need_audio_reset = false;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        if (!policy_.feed_epoch_current(feed_epoch)) return false;
        if (policy_.background()) return false;
        need_audio_reset = policy_.take_audio_reset_pending();
    }
    if (need_audio_reset) audio_.reset();
    audio_.decode(data, size, rtp_ts, [&](const int16_t *pcm, int samples) {
        if (!accepted || !token->load(std::memory_order_acquire)) return;
        if (!source_open_.load(std::memory_order_acquire) || !audio_track_) {
            drop_not_ready(samples);
            return;
        }
        EmssAudioOffer offer;
        EmssTrackFallback fallback;
        {
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            fallback = policy_.poll_track_open_fallback(steady_ms());
            offer = policy_.offer_audio(feed_epoch, samples);
        }
        log_track_open_fallback(fallback);
        if (offer.decision == EmssAudioDecision::DropEpoch ||
            offer.decision == EmssAudioDecision::DropBackground) {
            accepted = false;
            return;
        }
        if (!emss_audio_accepted(offer.decision)) return;
        const bool ok = timed_debug_call(audio_feed_timing_, [&] {
            return append_audio_locked(pcm, samples, offer.timing);
        });
        if (!ok) {
            audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (!token->load(std::memory_order_acquire)) return;
        {
            // A close/epoch/background transition racing this append must not advance policy state.
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            if (!policy_.audio_ready()) return;
            if (policy_.feed_epoch_current(feed_epoch) && !policy_.background()) {
                policy_.note_audio_fed(static_cast<uint32_t>(samples));
            }
        }
        if (audio_start_us_.load(std::memory_order_acquire) == 0) {
            const int64_t now = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
            audio_start_us_.store(now, std::memory_order_release);
        }
        audio_fed_wall_.fetch_add(static_cast<uint64_t>(std::max(0, samples)), std::memory_order_relaxed);
        appended = true;
    });
    // Only packets that reached the track count as delivered audio.
    return accepted && appended;
}

FeedTimingStats EmssMediaSink::video_feed_timing() const { return video_feed_timing_.snapshot(); }
FeedTimingStats EmssMediaSink::audio_feed_timing() const { return audio_feed_timing_.snapshot(); }
FeedTimingStats EmssMediaSink::audio_buffer_query_timing() const {
    return audio_buffer_query_timing_.snapshot();
}

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
