// Adapter exposing the WebRTC Stream implementation through session/signaling/transport ports.
// Stream owns the HTTP session and peer-connection protocol internals; this bridge lets the
// application SessionUseCase drive cloud/console start, keepalive and stop through ports.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "session_teardown.hpp"
#include "stream.hpp"
#include "ports/media_ports.hpp"
#include "ports/session_auth_port.hpp"
#include "ports/session_port.hpp"
#include "ports/signaling_port.hpp"
#include "ports/transport_port.hpp"

namespace xs {

class StreamSessionAdapter : public ports::SessionPort,
                             public ports::SignalingPort,
                             public ports::TransportPort {
public:
    using StreamObserver = std::function<void(Stream *)>;

    StreamSessionAdapter(ports::SessionAuthPort &auth, MediaSink &sink);
    ~StreamSessionAdapter() override;

    void set_options(StreamOptions options) { options_ = std::move(options); }
    void set_stream_observer(StreamObserver observer) { observer_ = std::move(observer); }
    Stream *stream() { return stream_.get(); }
    int remaining_playtime_seconds() const;
    // Cancels and joins the tracked session-DELETE worker before process/static teardown.
    void shutdown_teardown();
    // Blocks only on the calling worker until queued/in-flight session DELETEs finish; never
    // call on the UI thread.
    void quiesce_teardown() { teardown_.quiesce(); }

    // SessionPort
    Result<Session> start_cloud(const GameId &game_id) override;
    Result<Session> start_console(const ConsoleId &console_id) override;
    Result<Session> poll_state(const SessionId &id) override;
    Result<void> authorize_transfer(const SessionId &id, const AuthToken &transfer_token) override;
    Result<void> keep_alive(const SessionId &id) override;
    Result<void> stop(const SessionId &id, bool delete_session = true) override;
    void set_rumble_callback(RumbleCallback cb) override;

    // SignalingPort (the Stream owns the HTTP signaling exchange internally).
    Result<std::string> exchange_offer(const SessionId &id, const std::string &sdp_offer) override;
    Result<std::vector<std::string>> exchange_candidates(const SessionId &id,
                                                         const std::vector<std::string> &local) override;

    // TransportPort (the Stream owns the libdatachannel peer connection internally).
    Result<void> connect(const ports::TransportConfig &config) override;
    void disconnect() override;
    bool send_control(const std::string &message) override;
    bool send_input(const std::vector<std::byte> &report) override;
    void request_keyframe() override;
    void set_background(bool enabled) override;
    void set_picture_in_picture(bool enabled) override;
    StreamStats stats_snapshot() const override;

private:
    Result<Session> start_session(bool console, const std::string &id);
    void release_stream(bool delete_session = true);

    ports::SessionAuthPort &auth_;
    MediaSink &sink_;
    StreamOptions options_;
    SessionTeardown teardown_;
    std::unique_ptr<Stream> stream_;
    StreamObserver observer_;
    Session session_;
    bool background_ = false;
    bool picture_in_picture_ = false;
};

}  // namespace xs
