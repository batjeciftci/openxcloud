// Falsifying host unit tests for real Stream::stop(false) vs Stream::stop(true),
// ~Stream() idempotency, and StreamSessionAdapter deferred DELETE handling.
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "stream.hpp"
#include "stream_session_adapter.hpp"

namespace xs {

namespace {

class StubSessionAuth : public ports::SessionAuthPort {
public:
    int begin_calls = 0;
    int end_calls = 0;
    void begin_session() override { ++begin_calls; }
    void end_session() override { ++end_calls; }
    std::vector<ports::CloudCredential> cloud_credentials() override { return {cloud_credential()}; }
    ports::CloudCredential cloud_credential() override {
        ports::CloudCredential c;
        c.token = "test-cloud-token";
        c.base_uri = "https://example.invalid";
        return c;
    }
    ports::XhomeCredential xhome_credential() override {
        ports::XhomeCredential c;
        c.token = "test-console-token";
        c.base_uri = "https://console.invalid";
        return c;
    }
    std::string transfer_token() override { return {}; }
};

class NullMediaSink : public MediaSink {
public:
    bool video_frame(const std::byte *, size_t, bool, uint32_t, uint64_t) override { return true; }
    bool audio_packet(const std::byte *, size_t, uint32_t, uint64_t) override { return true; }
};

int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

}  // namespace

struct StreamStopTestAccess {
    static void arm_active_session(Stream &s, bool home_mode, const std::string &base,
                                   const std::string &session_path) {
        s.home_mode_ = home_mode;
        s.base_ = base;
        s.session_path_ = session_path;
        s.running_.store(true, std::memory_order_release);
    }

    static bool has_session_path(const Stream &s) { return !s.session_path_.empty(); }

    static void attach_active_stream(StreamSessionAdapter &adapter, PlaySource source,
                                     const std::string &target_id, const std::string &base,
                                     const std::string &session_path) {
        adapter.stream_ = std::make_unique<Stream>(adapter.auth_, adapter.sink_, adapter.options_);
        arm_active_session(*adapter.stream_, source == PlaySource::Console, base, session_path);
        adapter.session_ = {};
        adapter.session_.id = target_id;
        adapter.session_.source = source;
        if (source == PlaySource::Console) adapter.session_.console_id = target_id;
        else adapter.session_.game_id = target_id;
        adapter.session_.state = SessionState::Streaming;
    }
};

static void test_stream_stop_false_preserves_remote_and_destructor_is_idempotent() {
    StubSessionAuth auth;
    NullMediaSink sink;
    {
        Stream stream(auth, sink);
        CHECK(auth.begin_calls == 1);
        CHECK(auth.end_calls == 0);

        StreamStopTestAccess::arm_active_session(
            stream, false, "https://example.invalid", "v5/sessions/cloud/abc123");
        CHECK(stream.running());

        stream.stop(false);
        CHECK(!stream.running());
        CHECK(!StreamStopTestAccess::has_session_path(stream));
        CHECK(auth.end_calls == 1);

        // stop(false) must NEVER populate pending_session_delete_ (no immediate HTTP DELETE).
        auto immediate_del = stream.take_session_delete();
        CHECK(!immediate_del.has_value());

        // stop(false) stashes the DELETE metadata separately for explicit user cancel only.
        auto preserved_del = stream.take_preserved_session_delete();
        CHECK(preserved_del.has_value());
        if (preserved_del) {
            CHECK(preserved_del->url == "https://example.invalid/v5/sessions/cloud/abc123");
            CHECK(!preserved_del->home);
        }
        CHECK(!stream.take_preserved_session_delete().has_value());

        // Subsequent stop(true) and ~Stream() must be complete no-ops (never emit delayed DELETE).
        stream.stop(true);
        CHECK(!stream.take_session_delete().has_value());
        CHECK(auth.end_calls == 1);
    }
    CHECK(auth.end_calls == 1);
}

static void test_stream_stop_true_records_immediate_delete() {
    StubSessionAuth auth;
    NullMediaSink sink;
    {
        Stream stream(auth, sink);
        StreamStopTestAccess::arm_active_session(
            stream, true, "https://console.invalid", "v5/sessions/home/xyz789");
        CHECK(stream.running());

        stream.stop(true);
        CHECK(!stream.running());
        CHECK(auth.end_calls == 1);

        auto immediate_del = stream.take_session_delete();
        CHECK(immediate_del.has_value());
        if (immediate_del) {
            CHECK(immediate_del->url == "https://console.invalid/v5/sessions/home/xyz789");
            CHECK(immediate_del->home);
        }
        CHECK(!stream.take_session_delete().has_value());
        CHECK(!stream.take_preserved_session_delete().has_value());
    }
    CHECK(auth.end_calls == 1);
}

static void test_adapter_deferred_delete_preserves_same_target_and_flushes_different_target() {
    StubSessionAuth auth;
    NullMediaSink sink;
    std::mutex del_mutex;
    std::vector<std::string> deleted_urls;
    {
        StreamSessionAdapter adapter(
            auth, sink,
            [&](const SessionDeleteRequest &req, const SessionTeardown::CancelCheck &) {
                std::lock_guard<std::mutex> lock(del_mutex);
                deleted_urls.push_back(req.url);
            });

        // 1. Transient drop on cloud game-1 preserves remote session in deferred_session_delete_.
        StreamStopTestAccess::attach_active_stream(
            adapter, PlaySource::Cloud, "game-1", "https://example.invalid",
            "v5/sessions/cloud/preserved-1");
        CHECK(adapter.stop("game-1", false).ok());
        adapter.quiesce_teardown();
        CHECK(adapter.has_deferred_session_delete());
        {
            std::lock_guard<std::mutex> lock(del_mutex);
            CHECK(deleted_urls.empty());
        }

        // 2. Manual Reconnect to the SAME target (Cloud, "game-1") MUST NOT flush deferred DELETE.
        adapter.flush_deferred_session_delete_if_different({PlaySource::Cloud, "game-1"});
        adapter.quiesce_teardown();
        CHECK(adapter.has_deferred_session_delete());
        {
            std::lock_guard<std::mutex> lock(del_mutex);
            CHECK(deleted_urls.empty());
        }

        // 3. Switching to a DIFFERENT cloud target (Cloud, "game-2") MUST flush deferred DELETE.
        adapter.flush_deferred_session_delete_if_different({PlaySource::Cloud, "game-2"});
        adapter.quiesce_teardown();
        CHECK(!adapter.has_deferred_session_delete());
        {
            std::lock_guard<std::mutex> lock(del_mutex);
            CHECK(deleted_urls.size() == 1u);
            if (deleted_urls.size() == 1u) {
                CHECK(deleted_urls[0] == "https://example.invalid/v5/sessions/cloud/preserved-1");
            }
        }

        // 4. Different PlaySource with identical ID string (Console vs Cloud) MUST also flush.
        StreamStopTestAccess::attach_active_stream(
            adapter, PlaySource::Cloud, "shared-id", "https://example.invalid",
            "v5/sessions/cloud/preserved-2");
        CHECK(adapter.stop("shared-id", false).ok());
        CHECK(adapter.has_deferred_session_delete());
        adapter.flush_deferred_session_delete_if_different({PlaySource::Console, "shared-id"});
        adapter.quiesce_teardown();
        CHECK(!adapter.has_deferred_session_delete());
        {
            std::lock_guard<std::mutex> lock(del_mutex);
            CHECK(deleted_urls.size() == 2u);
            if (deleted_urls.size() == 2u) {
                CHECK(deleted_urls[1] == "https://example.invalid/v5/sessions/cloud/preserved-2");
            }
        }

        adapter.set_preserve_remote_on_start_failure(true);
        adapter.clear_deferred_session_delete();
        adapter.flush_deferred_session_delete();
        adapter.set_preserve_remote_on_start_failure(false);
        CHECK(adapter.stop("idle", false).ok());
        CHECK(adapter.stop("idle", true).ok());
        adapter.shutdown_teardown();
    }
}

}  // namespace xs

int main() {
    xs::test_stream_stop_false_preserves_remote_and_destructor_is_idempotent();
    xs::test_stream_stop_true_records_immediate_delete();
    xs::test_adapter_deferred_delete_preserves_same_target_and_flushes_different_target();
    printf("%d checks, %d failures\n", xs::g_checks, xs::g_fail);
    return xs::g_fail == 0 ? 0 : 1;
}
