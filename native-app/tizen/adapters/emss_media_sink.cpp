#if defined(__EMSCRIPTEN__)

#include "tizen/adapters/emss_media_sink.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <emscripten.h>

#include "core/ports/log_port.hpp"

namespace xs::tizen {

namespace {
constexpr const char *kVideoMime = "video/mp4; codecs=\"avc1.64002A\"";
constexpr const char *kAudioMime = "audio/webm; codecs=\"pcm\"";
constexpr uint32_t kAudioSampleRate = 48000;

bool op_ok(const samsung::wasm::OperationResult &result) {
    return result == samsung::wasm::OperationResult::kSuccess;
}

template <typename T>
bool result_ok(const samsung::wasm::Result<T> &result) {
    return static_cast<bool>(result);
}
}  // namespace

class EmssMediaSink::SourceListener final : public samsung::wasm::ElementaryMediaStreamSourceListener {
public:
    explicit SourceListener(EmssMediaSink &owner) : owner_(owner) {}
    void OnSourceOpen() override { owner_.on_source_open(); }
    void OnSourceClosed() override { owner_.on_source_closed(); }
    void OnSourceDetached() override { owner_.on_source_closed(); }
    void OnPipelineError(samsung::wasm::MediaPipelineError error, const char *message) override {
        (void)error;
        owner_.on_pipeline_error(message);
    }

private:
    EmssMediaSink &owner_;
};

class EmssMediaSink::MediaListener final : public samsung::html::HTMLMediaElementListener {
public:
    explicit MediaListener(EmssMediaSink &owner) : owner_(owner) {}
    void OnError(samsung::html::MediaError error, const char *message) override {
        (void)error;
        owner_.on_pipeline_error(message);
    }

private:
    EmssMediaSink &owner_;
};

class EmssMediaSink::TrackListener final : public samsung::wasm::ElementaryMediaTrackListener {
public:
    TrackListener(EmssMediaSink &owner, bool video) : owner_(owner), video_(video) {}
    void OnSessionIdChanged(samsung::wasm::SessionId session_id) override {
        owner_.on_session_id_changed(video_, session_id);
    }

private:
    EmssMediaSink &owner_;
    bool video_;
};

EmssMediaSink::EmssMediaSink(ports::AudioDecoderPort &audio, std::string element_id)
    : audio_(audio),
      element_id_(std::move(element_id)),
      media_(element_id_.c_str()),
      source_(samsung::wasm::ElementaryMediaStreamSource::Mode::kLowLatency),
      source_listener_(std::make_unique<SourceListener>(*this)),
      media_listener_(std::make_unique<MediaListener>(*this)),
      video_listener_(std::make_unique<TrackListener>(*this, true)),
      audio_listener_(std::make_unique<TrackListener>(*this, false)) {
    if (!media_.IsValid()) {
        fail("xc-video element is missing or invalid");
    } else if (!source_.IsValid()) {
        fail("EMSS ElementaryMediaStreamSource is unavailable");
    } else {
        if (!result_ok(media_.SetListener(media_listener_.get()))) {
            fail("HTMLMediaElement SetListener failed");
        } else if (!result_ok(media_.SetSrc(&source_))) {
            fail("HTMLMediaElement SetSrc failed");
        } else if (!result_ok(source_.SetListener(source_listener_.get()))) {
            fail("EMSS SetListener failed");
        }
    }
}

EmssMediaSink::~EmssMediaSink() {
    close();
    std::lock_guard<std::mutex> wake_lock(wake_mutex_);
    wake_ = nullptr;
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
    if (failed_.exchange(true)) return;
    LOGE("video", "EMSS sink failed: %s", reason.c_str());
    notify_wake();
}

void EmssMediaSink::set_video_info(int width, int height, int fps) {
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        video_width_ = std::max(1, width);
        video_height_ = std::max(1, height);
        video_fps_ = fps > 0 ? fps : 60;
        video_info_received_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.set_video_info(width, height, fps);
    }
}

bool EmssMediaSink::supports_video_resolution(int width, int height) const {
    (void)width;
    (void)height;
    return true;
}

void EmssMediaSink::set_audio_target_ms(int ms) { audio_target_ms_.store(ms, std::memory_order_relaxed); }

void EmssMediaSink::set_feed_epoch(uint64_t epoch) {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    policy_.set_feed_epoch(epoch);
}

void EmssMediaSink::set_background(bool bg) {
    background_.store(bg, std::memory_order_release);
    std::lock_guard<std::mutex> lock(policy_mutex_);
    policy_.set_background(bg);
}

void EmssMediaSink::set_display_area(int x, int y, int w, int h) {
    EM_ASM({
        if (window.xcSetVideoRect) window.xcSetVideoRect($0, $1, $2, $3);
    }, x, y, w, h);
    pip_failed_.store(false, std::memory_order_relaxed);
}

bool EmssMediaSink::take_pip_failure() { return pip_failed_.exchange(false); }

bool EmssMediaSink::take_keyframe_request() {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.take_keyframe_request();
}

bool EmssMediaSink::failed() const { return failed_.load(std::memory_order_acquire); }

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
    return policy_.audio_dropped_samples() + audio_dropped_not_ready_.load(std::memory_order_relaxed);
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

void EmssMediaSink::close() {
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        video_info_received_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.reset();
    }
    source_open_.store(false, std::memory_order_release);
    background_.store(false, std::memory_order_release);
    close_requested_.store(true, std::memory_order_release);
}

void EmssMediaSink::on_source_open() {
    refresh_session_ids();
    source_open_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_source_open();
    }
    LOGI("video", "EMSS source open");
    const auto play_result = media_.Play([](samsung::wasm::OperationResult result) {
        if (!op_ok(result)) LOGW("video", "EMSS media Play completion %d", static_cast<int>(result));
    });
    if (!result_ok(play_result)) LOGW("video", "EMSS media Play request failed");
}

void EmssMediaSink::on_source_closed() {
    source_open_.store(false, std::memory_order_release);
    closing_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_source_closed();
    }
}

void EmssMediaSink::on_pipeline_error(const char *message) {
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.note_video_error();
    }
    fail(message && *message ? message : "EMSS pipeline error");
}

void EmssMediaSink::refresh_session_ids() {
    std::lock_guard<std::mutex> lock(tracks_mutex_);
    if (video_track_) {
        const auto created = video_track_->GetSessionId();
        if (result_ok(created)) video_session_id_.store(*created, std::memory_order_release);
    }
    if (audio_track_) {
        const auto created = audio_track_->GetSessionId();
        if (result_ok(created)) audio_session_id_.store(*created, std::memory_order_release);
    }
}

void EmssMediaSink::on_session_id_changed(bool video, int32_t session_id) {
    if (video) {
        video_session_id_.store(session_id, std::memory_order_release);
    } else {
        audio_session_id_.store(session_id, std::memory_order_release);
    }
}

void EmssMediaSink::pump() {
    if (failed_.load(std::memory_order_acquire)) return;
    if (close_requested_.exchange(false, std::memory_order_acq_rel)) {
        if (pipeline_started_.load(std::memory_order_acquire) && !closing_.load(std::memory_order_acquire)) {
            closing_.store(true, std::memory_order_release);
            const auto pause_result = media_.Pause();
            if (!result_ok(pause_result)) LOGW("video", "EMSS media Pause request failed");
            const auto close_result = source_.Close([this](samsung::wasm::OperationResult result) {
                if (!op_ok(result)) LOGW("video", "EMSS Close completion %d", static_cast<int>(result));
                pipeline_started_.store(false, std::memory_order_release);
                on_source_closed();
            });
            if (!result_ok(close_result)) {
                LOGW("video", "EMSS Close request failed");
                pipeline_started_.store(false, std::memory_order_release);
                on_source_closed();
            }
        } else if (!closing_.load(std::memory_order_acquire)) {
            pipeline_started_.store(false, std::memory_order_release);
        }
        return;
    }
    if (closing_.load(std::memory_order_acquire)) return;
    if (pipeline_started_.load(std::memory_order_acquire)) return;

    int width = 0, height = 0, fps = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        if (!video_info_received_) return;
        width = video_width_;
        height = video_height_;
        fps = video_fps_;
    }

    bool tracks_added = false;
    {
        std::lock_guard<std::mutex> lock(tracks_mutex_);
        tracks_added = tracks_added_;
    }
    if (!tracks_added) {
        samsung::wasm::ElementaryVideoTrackConfig video_config(
            kVideoMime, std::vector<uint8_t>{}, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
            static_cast<uint32_t>(std::max(1, fps)), 1);
        auto video_result = source_.AddTrack(video_config);
        if (!result_ok(video_result)) {
            fail("EMSS AddTrack(video) failed: " + std::to_string(static_cast<int>(video_result.operation_result)));
            return;
        }
        samsung::wasm::ElementaryAudioTrackConfig audio_config(
            kAudioMime, std::vector<uint8_t>{}, samsung::wasm::SampleFormat::kS16,
            samsung::wasm::ChannelLayout::kStereo, kAudioSampleRate);
        auto audio_result = source_.AddTrack(audio_config);
        if (!result_ok(audio_result)) {
            fail("EMSS AddTrack(audio) failed: " + std::to_string(static_cast<int>(audio_result.operation_result)));
            return;
        }
        std::lock_guard<std::mutex> lock(tracks_mutex_);
        video_track_.emplace(std::move(*video_result));
        audio_track_.emplace(std::move(*audio_result));
        const auto video_listener_result = video_track_->SetListener(video_listener_.get());
        const auto audio_listener_result = audio_track_->SetListener(audio_listener_.get());
        if (!result_ok(video_listener_result) || !result_ok(audio_listener_result)) {
            fail("EMSS track listener registration failed");
            return;
        }
        tracks_added_ = true;
    }

    pipeline_started_.store(true, std::memory_order_release);
    const auto open_result = source_.Open([this](samsung::wasm::OperationResult result) {
        if (!op_ok(result)) {
            std::string message = "EMSS Open completion " + std::to_string(static_cast<int>(result));
            pipeline_started_.store(false, std::memory_order_release);
            fail(message);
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
                                        const EmssPacketTiming &timing) {
    if (!video_track_ || !video_track_->IsValid()) return false;
    const int32_t session_id = video_session_id_.load(std::memory_order_acquire);
    int width = 0, height = 0, fps = 0;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        width = video_width_;
        height = video_height_;
        fps = video_fps_;
    }
    samsung::wasm::ElementaryMediaPacket packet{};
    packet.pts = samsung::wasm::Seconds(timing.pts);
    packet.dts = samsung::wasm::Seconds(timing.dts);
    packet.duration = samsung::wasm::Seconds(timing.duration);
    packet.is_key_frame = keyframe;
    packet.data_size = size;
    packet.data = data;
    packet.width = static_cast<uint32_t>(std::max(1, width));
    packet.height = static_cast<uint32_t>(std::max(1, height));
    packet.framerate_num = static_cast<uint32_t>(std::max(1, fps));
    packet.framerate_den = 1;
    packet.session_id = session_id;
    return result_ok(video_track_->AppendPacket(packet));
}

bool EmssMediaSink::append_audio_locked(const int16_t *pcm, int samples, const EmssPacketTiming &timing) {
    if (!audio_track_ || !audio_track_->IsValid() || samples <= 0) return false;
    const int32_t session_id = audio_session_id_.load(std::memory_order_acquire);
    samsung::wasm::ElementaryMediaPacket packet{};
    packet.pts = samsung::wasm::Seconds(timing.pts);
    packet.dts = samsung::wasm::Seconds(timing.dts);
    packet.duration = samsung::wasm::Seconds(timing.duration);
    packet.is_key_frame = false;
    packet.data_size = static_cast<size_t>(samples) * ports::AudioDecoderPort::kChannels * sizeof(int16_t);
    packet.data = pcm;
    packet.session_id = session_id;
    return result_ok(audio_track_->AppendPacket(packet));
}

bool EmssMediaSink::video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t rtp_ts,
                                uint64_t feed_epoch) {
    if (failed_.load(std::memory_order_acquire)) return false;
    EmssVideoOffer offer;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        offer = policy_.offer_video(feed_epoch, keyframe, rtp_ts);
    }
    switch (offer.decision) {
        case EmssVideoDecision::DropEpoch:
        case EmssVideoDecision::DropBackground:
            return false;
        case EmssVideoDecision::DropNotOpen:
        case EmssVideoDecision::DropGate:
            return true;
        case EmssVideoDecision::Accept:
            break;
    }
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(tracks_mutex_);
        if (!source_open_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.note_video_error();
            return true;
        }
        ok = timed_debug_call(video_feed_timing_, [&] { return append_video_locked(data, size, keyframe, offer.timing); });
    }
    if (!ok) {
        {
            std::lock_guard<std::mutex> lock(policy_mutex_);
            policy_.note_video_error();
        }
        if (errors() <= 10) LOGW("video", "EMSS video append failed");
    }
    return true;
}

bool EmssMediaSink::audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts, uint64_t feed_epoch) {
    if (failed_.load(std::memory_order_acquire)) return false;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        if (!policy_.feed_epoch_current(feed_epoch)) return false;
        if (policy_.background()) return false;
    }
    auto drop_not_ready = [this](int samples) {
        if (samples <= 0) return;
        uint64_t value = audio_dropped_not_ready_.load(std::memory_order_relaxed);
        EmssMediaSinkPolicy::add_bounded(value, static_cast<uint64_t>(samples));
        audio_dropped_not_ready_.store(value, std::memory_order_relaxed);
    };
    bool accepted = true;
    audio_.decode(data, size, rtp_ts, [&](const int16_t *pcm, int samples) {
        if (!accepted) return;
        EmssAudioOffer offer;
        {
            std::lock_guard<std::mutex> lock(policy_mutex_);
            offer = policy_.offer_audio(feed_epoch, samples);
        }
        if (offer.decision == EmssAudioDecision::DropEpoch ||
            offer.decision == EmssAudioDecision::DropBackground) {
            accepted = false;
            return;
        }
        if (offer.decision == EmssAudioDecision::DropInvalid) return;
        if (!source_open_.load(std::memory_order_acquire)) {
            drop_not_ready(samples);
            return;
        }
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(tracks_mutex_);
            if (!audio_track_) {
                drop_not_ready(samples);
                return;
            }
            ok = timed_debug_call(audio_feed_timing_, [&] { return append_audio_locked(pcm, samples, offer.timing); });
        }
        if (!ok) {
            audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (audio_start_us_.load(std::memory_order_acquire) == 0) {
            const int64_t now = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
            audio_start_us_.store(now, std::memory_order_release);
        }
        audio_fed_wall_.fetch_add(static_cast<uint64_t>(std::max(0, samples)), std::memory_order_relaxed);
    });
    return accepted;
}

FeedTimingStats EmssMediaSink::video_feed_timing() const { return video_feed_timing_.snapshot(); }
FeedTimingStats EmssMediaSink::audio_feed_timing() const { return audio_feed_timing_.snapshot(); }
FeedTimingStats EmssMediaSink::audio_buffer_query_timing() const {
    return audio_buffer_query_timing_.snapshot();
}

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
