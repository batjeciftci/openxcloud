#include "adapters/transport/webrtc/stream_session_adapter.hpp"

#include <exception>

#include "core/ports/log_port.hpp"

namespace xs {

StreamSessionAdapter::~StreamSessionAdapter() { release_stream(); }

void StreamSessionAdapter::release_stream() {
    if (stream_) {
        Stream *stream = stream_.get();
        try {
            stream->stop();
        } catch (const std::exception &e) {
            LOGW("stream", "Session stop failed during cleanup: %s", e.what());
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
    release_stream();
    stream_ = std::make_unique<Stream>(auth_, sink_, options_);
    stream_->set_background(background_);
    stream_->set_picture_in_picture(picture_in_picture_);
    if (observer_) observer_(stream_.get());
    try {
        if (console) stream_->start_console(id);
        else stream_->start(id);
    } catch (...) {
        release_stream();
        throw;
    }
    session_ = {};
    session_.id = id;
    session_.source = console ? PlaySource::Console : PlaySource::Cloud;
    if (console) session_.console_id = id;
    else session_.game_id = id;
    session_.state = SessionState::Streaming;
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

Result<Session> StreamSessionAdapter::poll_state(const SessionId &) { return session_; }

Result<void> StreamSessionAdapter::authorize_transfer(const SessionId &, const AuthToken &) {
    return Result<void>{};
}

Result<void> StreamSessionAdapter::keep_alive(const SessionId &) { return Result<void>{}; }

Result<void> StreamSessionAdapter::stop(const SessionId &) {
    release_stream();
    return Result<void>{};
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

bool StreamSessionAdapter::network_trouble() const {
    return stream_ && stream_->network_trouble();
}

}  // namespace xs
