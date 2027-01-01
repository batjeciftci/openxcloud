// Deterministic in-memory fakes for core ports, used by host tests. No OS, network or time.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "domain/auth.hpp"
#include "domain/catalog.hpp"
#include "domain/console.hpp"
#include "domain/errors.hpp"
#include "domain/game.hpp"
#include "domain/input.hpp"
#include "domain/player_profile.hpp"
#include "domain/recently_played.hpp"
#include "domain/session.hpp"
#include "domain/social.hpp"
#include "ports/artwork_port.hpp"
#include "ports/auth_port.hpp"
#include "ports/catalog_port.hpp"
#include "ports/clock_port.hpp"
#include "ports/http_port.hpp"
#include "ports/input_port.hpp"
#include "ports/log_port.hpp"
#include "ports/media_ports.hpp"
#include "ports/session_port.hpp"
#include "ports/signaling_port.hpp"
#include "ports/social_port.hpp"
#include "ports/storage_port.hpp"
#include "ports/transport_port.hpp"
#include "ports/window_port.hpp"

namespace xs::fake {

using namespace xs::ports;

class AuthPort : public xs::ports::AuthPort {
public:
    bool signed_in = false;
    PlayerProfile user;
    SignInRequest pending;
    bool cloud_available_value = true;
    bool cloud_region_unavailable_value = false;
    std::optional<DomainError> sign_in_error;
    std::optional<DomainError> restore_error;
    std::optional<DomainError> profile_error;
    bool has_session() const override { return signed_in; }
    bool cloud_available() const override { return cloud_available_value; }
    bool cloud_region_unavailable() const override { return cloud_region_unavailable_value; }
    Result<AuthSession> sign_in(const CodeCallback &on_code, const CancelCheck &cancelled) override {
        if (cancelled && cancelled()) return Result<AuthSession>::failure({"cancelled", "sign_in.cancelled"});
        if (sign_in_error) return Result<AuthSession>::failure(*sign_in_error);
        if (on_code) on_code(pending);
        signed_in = true;
        return AuthSession{{"fake-token", 0}, "account-1"};
    }
    Result<AuthSession> restore_session() override {
        if (!signed_in) return Result<AuthSession>::failure({"unauthenticated", "auth.required"});
        if (restore_error) return Result<AuthSession>::failure(*restore_error);
        return AuthSession{{"fake-token", 0}, "account-1"};
    }
    Result<PlayerProfile> profile() override {
        if (profile_error) return Result<PlayerProfile>::failure(*profile_error);
        return user;
    }
    void sign_out() override { signed_in = false; }
};

class CatalogPort : public xs::ports::CatalogPort {
public:
    std::vector<Game> game_pass;
    std::vector<Game> owned_and_free;
    std::vector<RecentlyPlayedEntry> recent;
    std::vector<Console> consoles;
    int wait = 0;

    Result<std::vector<Game>> list_games(CatalogOffering offering) override {
        return offering == CatalogOffering::GamePass ? game_pass : owned_and_free;
    }
    Result<RecentlyPlayed> recently_played(int max) override {
        RecentlyPlayed out;
        for (const auto &e : recent) {
            if (static_cast<int>(out.entries.size()) >= max) break;
            out.entries.push_back(e);
        }
        return out;
    }
    Result<std::vector<Console>> list_consoles() override { return consoles; }
    Result<std::string> wait_text(const GameId &) override { return std::to_string(wait); }
};

class StoragePort : public xs::ports::StoragePort {
public:
    std::map<std::string, std::string> files;
    Result<std::optional<std::string>> load(const std::string &key) override {
        auto it = files.find(key);
        if (it == files.end()) return std::optional<std::string>{};
        return std::optional<std::string>{it->second};
    }
    Result<void> save(const std::string &key, const std::string &value) override {
        files[key] = value;
        return Result<void>{};
    }
    Result<void> remove(const std::string &key) override {
        files.erase(key);
        return Result<void>{};
    }
    std::string cache_path(const std::string &key) override { return "fake-cache/" + key; }
};

class ClockPort : public xs::ports::ClockPort {
public:
    int64_t now = 0;
    int64_t monotonic_ms() override { return now; }
    double unix_seconds() override { return static_cast<double>(now) / 1000.0; }
    void sleep_ms(int ms) override { now += ms; }
};

class WindowPort : public xs::ports::WindowPort {
public:
    bool opened = false;
    bool exclusive = false;
    bool fullscreen = false;
    bool fullscreen_supported = true;
    int set_fullscreen_calls = 0;
    Result<void> open(const WindowConfig &cfg) override {
        opened = true;
        fullscreen = cfg.fullscreen;
        return Result<void>{};
    }
    void close() override { opened = false; }
    void set_gamepad_exclusive(bool enabled) override { exclusive = enabled; }
    void pump_events() override {}
    bool set_fullscreen(bool fs) override {
        ++set_fullscreen_calls;
        if (!fullscreen_supported) return false;
        fullscreen = fs;
        return true;
    }
    bool is_fullscreen() const override { return fullscreen; }
};

class SessionPort : public xs::ports::SessionPort {
public:
    Session session;
    bool started = false;
    bool stopped = false;
    bool last_delete_session = true;
    int stop_calls = 0;
    Result<Session> start_cloud(const GameId &game_id) override {
        started = true;
        session = Session{"s1", "fake-host", PlaySource::Cloud, game_id, std::nullopt, SessionState::Starting, {}};
        return session;
    }
    Result<Session> start_console(const ConsoleId &console_id) override {
        started = true;
        session = Session{"s2", "fake-host", PlaySource::Console, std::nullopt, console_id, SessionState::Starting, {}};
        return session;
    }
    Result<Session> poll_state(const SessionId &) override { return session; }
    Result<void> authorize_transfer(const SessionId &, const AuthToken &) override { return Result<void>{}; }
    Result<void> keep_alive(const SessionId &) override { return Result<void>{}; }
    Result<void> stop(const SessionId &, bool delete_session = true) override {
        stopped = true;
        last_delete_session = delete_session;
        ++stop_calls;
        return Result<void>{};
    }
};

class SignalingPort : public xs::ports::SignalingPort {
public:
    std::string answer = "fake-answer";
    Result<std::string> exchange_offer(const SessionId &, const std::string &) override { return answer; }
    Result<std::vector<std::string>> exchange_candidates(const SessionId &, const std::vector<std::string> &local) override {
        return local;
    }
};

class TransportPort : public xs::ports::TransportPort {
public:
    bool connected = false;
    bool keyframe_requested = false;
    bool background = false;
    bool picture_in_picture = false;
    StreamStats snapshot;
    std::vector<std::string> controls;
    std::vector<std::vector<std::byte>> inputs;
    Result<void> connect(const TransportConfig &) override {
        connected = true;
        return Result<void>{};
    }
    void disconnect() override { connected = false; }
    bool send_control(const std::string &message) override {
        controls.push_back(message);
        return connected;
    }
    bool send_input(const std::vector<std::byte> &report) override {
        inputs.push_back(report);
        return connected;
    }
    void request_keyframe() override { keyframe_requested = true; }
    void set_background(bool enabled) override { background = enabled; }
    void set_picture_in_picture(bool enabled) override { picture_in_picture = enabled; }
    StreamStats stats_snapshot() const override { return snapshot; }
};

class InputSourcePort : public xs::ports::InputSourcePort {
public:
    std::vector<InputEvent> queued;
    void start(Callback) override {}
    void stop() override {}
    std::vector<InputEvent> poll() override { return queued; }
};

class HttpPort : public xs::ports::HttpPort {
public:
    HttpResponse response{200, "{}", ""};
    std::vector<HttpRequest> requests;
    Result<HttpResponse> send(const HttpRequest &request) override {
        requests.push_back(request);
        return response;
    }
};

class LogPort : public xs::ports::LogPort {
public:
    std::vector<std::string> lines;
    void log(LogLevel, const char *tag, const std::string &message) override {
        lines.push_back(std::string(tag) + ": " + message);
    }
};

class ArtworkPort : public xs::ports::ArtworkPort {
public:
    Result<std::vector<ArtworkMeta>> fetch_meta(const std::vector<ProductId> &ids) override {
        std::vector<ArtworkMeta> out;
        for (const auto &id : ids) {
            ArtworkMeta meta;
            meta.id = id;
            meta.name = "Name " + id;
            meta.tile_url = "tile-" + id;
            meta.hero_url = "hero-" + id;
            out.push_back(std::move(meta));
        }
        return out;
    }
    Result<ImageBytes> fetch_image(const std::string &, const std::string &) override {
        return ImageBytes{"fake-image", true};
    }
};

class FakeSocialPort : public xs::ports::SocialPort {
public:
    std::vector<AchievementSummary> achievements;
    std::vector<FriendPresence> friends;
    std::vector<PlaytimeSummary> playtimes;
    OwnPresenceStatus own_presence = OwnPresenceStatus::Unknown;
    std::optional<DomainError> achievements_error;
    std::optional<DomainError> friends_error;
    std::optional<DomainError> playtimes_error;
    std::optional<DomainError> own_presence_error;

    Result<std::vector<AchievementSummary>> fetch_recent_achievements(int max_items = 25) override {
        if (achievements_error) return Result<std::vector<AchievementSummary>>::failure(*achievements_error);
        std::vector<AchievementSummary> out;
        if (max_items <= 0) return out;
        const size_t limit = static_cast<size_t>(max_items);
        for (const auto &item : achievements) {
            if (out.size() >= limit) break;
            out.push_back(item);
        }
        return out;
    }
    Result<std::vector<FriendPresence>> fetch_friends(int max_items = 40) override {
        if (friends_error) return Result<std::vector<FriendPresence>>::failure(*friends_error);
        std::vector<FriendPresence> out;
        if (max_items <= 0) return out;
        const size_t limit = static_cast<size_t>(max_items);
        for (const auto &item : friends) {
            if (out.size() >= limit) break;
            out.push_back(item);
        }
        return out;
    }
    Result<std::vector<PlaytimeSummary>> fetch_playtimes(const std::vector<std::string> &) override {
        if (playtimes_error) return Result<std::vector<PlaytimeSummary>>::failure(*playtimes_error);
        return playtimes;
    }
    Result<OwnPresenceStatus> fetch_own_presence() override {
        if (own_presence_error) return Result<OwnPresenceStatus>::failure(*own_presence_error);
        return own_presence;
    }
};

}  // namespace xs::fake
