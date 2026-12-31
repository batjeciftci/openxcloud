#include "stream_session_adapter.hpp"

#include <exception>

#include "http.hpp"
#include "ports/log_port.hpp"

namespace xs {

namespace {

void default_delete_session(const SessionDeleteRequest &request,
                            const SessionTeardown::CancelCheck &cancelled) {
    const char *kind = request.home ? "Remote Play" : "Cloud";
    if (cancelled && cancelled()) {
        LOGI("stream", "%s session delete cancelled at shutdown", kind);
        return;
    }
    try {
        http::RequestOptions options;
        options.timeout_ms = 5000;
        options.connect_timeout_ms = 3000;
        options.cancelled = cancelled;
        options.prefer_system_tls = request.prefer_system_tls;
        if (request.prefer_system_tls) {
            options.allow_native_fallback = false;
            options.fallback_headers = request.fallback_headers;
        }
        Response r = http::request("DELETE", request.url, request.headers, {}, options);
        if (cancelled && cancelled())
            LOGI("stream", "%s session delete cancelled at shutdown", kind);
        else
            LOGI("stream", "%s session deleted -> %ld", kind, r.status);
    } catch (const std::exception &e) {
        LOGW("stream", "Session delete failed: %s", e.what());
    }
}

}  // namespace

StreamSessionAdapter::StreamSessionAdapter(ports::SessionAuthPort &auth, MediaSink &sink,
                                           SessionTeardown::DeleteFn delete_fn)
    : auth_(auth), sink_(sink),
      teardown_(delete_fn ? std::move(delete_fn) : SessionTeardown::DeleteFn(default_delete_session)) {}

StreamSessionAdapter::~StreamSessionAdapter() {
    release_stream(true);
    flush_deferred_session_delete();
    shutdown_teardown();
}

void StreamSessionAdapter::shutdown_teardown() { teardown_.shutdown(); }

void StreamSessionAdapter::flush_deferred_session_delete() {
    std::optional<SessionDeleteRequest> req;
    {
        std::lock_guard<std::mutex> lock(deferred_delete_mutex_);
        if (deferred_session_delete_) {
            req = std::move(deferred_session_delete_->request);
            deferred_session_delete_.reset();
        }
    }
    if (req) teardown_.enqueue(std::move(*req));
}

void StreamSessionAdapter::flush_deferred_session_delete_if_different(
    const application::SessionTarget &requested) {
    std::optional<SessionDeleteRequest> req;
    {
        std::lock_guard<std::mutex> lock(deferred_delete_mutex_);
        const std::optional<application::SessionTarget> preserved =
            deferred_session_delete_ ? std::make_optional(deferred_session_delete_->target)
                                     : std::nullopt;
        if (application::should_flush_preserved_session(preserved, requested)) {
            req = std::move(deferred_session_delete_->request);
            deferred_session_delete_.reset();
        }
    }
    if (req) teardown_.enqueue(std::move(*req));
}

void StreamSessionAdapter::clear_deferred_session_delete() {
    std::lock_guard<std::mutex> lock(deferred_delete_mutex_);
    deferred_session_delete_.reset();
}

bool StreamSessionAdapter::has_deferred_session_delete() const {
    std::lock_guard<std::mutex> lock(deferred_delete_mutex_);
    return deferred_session_delete_.has_value();
}

void StreamSessionAdapter::release_stream(bool delete_session) {
    if (stream_) {
        Stream *stream = stream_.get();
        const application::SessionTarget target{session_.source, session_.id};
        try {
            stream->stop(delete_session);
        } catch (const std::exception &e) {
            LOGW("stream", "Session stop failed during cleanup: %s", e.what());
        }
        if (delete_session) {
            if (auto request = stream->take_session_delete()) {
                clear_deferred_session_delete();
                teardown_.enqueue(std::move(*request));
            }
        } else {
            (void)stream->take_session_delete();
            if (auto preserved = stream->take_preserved_session_delete()) {
                std::lock_guard<std::mutex> lock(deferred_delete_mutex_);
                deferred_session_delete_ = DeferredSessionDelete{target, std::move(*preserved)};
            }
        }
        if (observer_) observer_(nullptr);
        stream_.reset();
    }
    session_ = {};
    session_.state = SessionState::Failed;
    background_ = false;
    picture_in_picture_ = false;
}

Result<Session> StreamSessionAdapter::start_session(bool console, const std::string &id) {
    release_stream(true);
    teardown_.quiesce();  // prior session DELETE must finish before the next session starts
    stream_ = std::make_unique<Stream>(auth_, sink_, options_);
    stream_->set_background(background_);
    stream_->set_picture_in_picture(picture_in_picture_);
    if (observer_) observer_(stream_.get());
    try {
        if (console) stream_->start_console(id);
        else stream_->start(id);
    } catch (const Stream::Cancelled &) {
        release_stream(true);
        flush_deferred_session_delete();
        throw;
    } catch (...) {
        const bool preserve = preserve_remote_on_start_failure_.load(std::memory_order_acquire);
        release_stream(!preserve);
        if (!preserve) flush_deferred_session_delete();
        throw;
    }
    clear_deferred_session_delete();
    session_ = {};
    session_.id = id;
    session_.source = console ? PlaySource::Console : PlaySource::Cloud;
    if (console) session_.console_id = id;
    else session_.game_id = id;
    session_.state = SessionState::Streaming;
    session_.queue.remaining_playtime_seconds = stream_ ? stream_->remaining_playtime_seconds() : 0;
    return session_;
}

Result<Session> StreamSessionAdapter::start_cloud(const GameId &game_id) {
    try {
        return start_session(false, game_id);
    } catch (const Stream::Cancelled &e) {
        return Result<Session>::failure({"cancelled", e.what()});
    } catch (const std::exception &e) {
        return Result<Session>::failure({"session.start", e.what()});
    }
}

Result<Session> StreamSessionAdapter::start_console(const ConsoleId &console_id) {
    try {
        return start_session(true, console_id);
    } catch (const Stream::Cancelled &e) {
        return Result<Session>::failure({"cancelled", e.what()});
    } catch (const std::exception &e) {
        return Result<Session>::failure({"session.start", e.what()});
    }
}

Result<Session> StreamSessionAdapter::poll_state(const SessionId &) {
    if (stream_) session_.queue.remaining_playtime_seconds = stream_->remaining_playtime_seconds();
    return session_;
}

int StreamSessionAdapter::remaining_playtime_seconds() const {
    return stream_ ? stream_->remaining_playtime_seconds() : 0;
}

Result<void> StreamSessionAdapter::authorize_transfer(const SessionId &, const AuthToken &) {
    return Result<void>{};
}

Result<void> StreamSessionAdapter::keep_alive(const SessionId &) { return Result<void>{}; }

Result<void> StreamSessionAdapter::stop(const SessionId &, bool delete_session) {
    release_stream(delete_session);
    return Result<void>{};
}

void StreamSessionAdapter::set_rumble_callback(RumbleCallback cb) {
    options_.on_rumble = cb;
    if (stream_) stream_->set_rumble_callback(std::move(cb));
}

Result<std::string> StreamSessionAdapter::exchange_offer(const SessionId &, const std::string &) {
    return Result<std::string>::failure({"session.signaling_internal", "session.signaling_internal"});
}

Result<std::vector<std::string>> StreamSessionAdapter::exchange_candidates(const SessionId &,
                                                                          const std::vector<std::string> &) {
    return std::vector<std::string>{};
}

Result<void> StreamSessionAdapter::connect(const ports::TransportConfig &) { return Result<void>{}; }

void StreamSessionAdapter::disconnect() {}

bool StreamSessionAdapter::send_control(const std::string &) { return false; }

bool StreamSessionAdapter::send_input(const std::vector<std::byte> &) { return false; }

void StreamSessionAdapter::request_keyframe() {
    if (stream_) stream_->request_keyframe();
}

void StreamSessionAdapter::set_background(bool enabled) {
    background_ = enabled;
    if (stream_) stream_->set_background(enabled);
}

void StreamSessionAdapter::set_picture_in_picture(bool enabled) {
    picture_in_picture_ = enabled;
    if (stream_) stream_->set_picture_in_picture(enabled);
}

StreamStats StreamSessionAdapter::stats_snapshot() const {
    return stream_ ? stream_->stats() : StreamStats{};
}

}  // namespace xs
