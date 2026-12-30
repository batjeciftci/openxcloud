// Focused host tests for the diagnostics bridge: redaction, bounded rings, protocol framing,
// semantic action validation/gating and local socket request/response limits/timeouts.
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "diagnostics_local.hpp"
#include "diagnostics_protocol.hpp"
#include "diagnostics_ring.hpp"
#include "application/diagnostics_redaction.hpp"
#include "application/ui_automation.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

static void test_redaction() {
    using application::redact_secrets;
    CHECK_EQ(redact_secrets("token=abc123"), std::string("token=[redacted]"));
    CHECK_EQ(redact_secrets("Bearer abc123"), std::string("Bearer [redacted]"));
    CHECK_EQ(redact_secrets("Authorization: Bearer abc123"), std::string("Authorization: [redacted]"));
    CHECK_EQ(redact_secrets("{\"email\":\"user@example.com\"}"), std::string("{\"email\":\"[redacted]\"}"));
    CHECK_EQ(redact_secrets("contact user@example.com now"), std::string("contact [redacted-email] now"));
    CHECK_EQ(redact_secrets("{\"gamertag\":\"Player#1234\"}"), std::string("{\"gamertag\":\"[redacted]\"}"));
    CHECK_EQ(redact_secrets("{\"user_code\":\"ABCD-EFGH\"}"), std::string("{\"user_code\":\"[redacted]\"}"));
    CHECK_EQ(redact_secrets("code ABCD-EFGH"), std::string("code [redacted-code]"));
    CHECK_EQ(redact_secrets("https://www.microsoft.com/link?otc=ABCD-EFGH&x=1"),
             std::string("https://www.microsoft.com/link?[redacted]"));
    CHECK_EQ(redact_secrets("path https://example.com/a/b?secret=1 done"),
             std::string("path https://example.com/a/b?[redacted] done"));
    CHECK(redact_secrets("https://example.com/path").find("https://example.com/path") != std::string::npos);
    CHECK_EQ(redact_secrets("peer 192.168.1.20:54321"), std::string("peer [redacted-ip]:54321"));
    CHECK_EQ(redact_secrets("mac AA:BB:CC:DD:EE:FF"), std::string("mac [redacted-mac]"));
    CHECK_EQ(redact_secrets("v6 2001:db8::1"), std::string("v6 [redacted-ip]"));
    CHECK_EQ(redact_secrets("v6 ::1"), std::string("v6 [redacted-ip]"));
    CHECK_EQ(redact_secrets("time 12:34:56.789"), std::string("time 12:34:56.789"));
    std::string long_token(40, 'A');
    CHECK_EQ(redact_secrets("blob " + long_token), std::string("blob [redacted-token]"));
    CHECK_EQ(redact_secrets("Cloud catalog: 12 titles, 3 recent"), std::string("Cloud catalog: 12 titles, 3 recent"));
    CHECK_EQ(redact_secrets("Sign-in code shown (expires in 900 s)"),
             std::string("Sign-in code shown (expires in 900 s)"));

    ports::DiagnosticState st;
    st.screen = "error";
    st.error_message = "failed for user@example.com token=SECRET";
    st.actions.push_back({"x", "mail user@example.com", "item", false, false});
    st.stream.item = "AA:BB:CC:DD:EE:FF";
    auto clean = application::sanitize_diagnostic_state(st);
    CHECK(clean.error_message.find("user@example.com") == std::string::npos);
    CHECK(clean.error_message.find("SECRET") == std::string::npos);
    CHECK(clean.actions[0].label.find("user@example.com") == std::string::npos);
    CHECK(clean.stream.item.find("AA:BB") == std::string::npos);
    CHECK_EQ(redact_secrets("Gamertag Player#1234 signed in", {"Player#1234"}),
             std::string("Gamertag [redacted] signed in"));
    CHECK_EQ(redact_secrets("code abcd efgh and ABCD", {"abcd"}), std::string("code [redacted] efgh and [redacted]"));

    // Companion Cast-to-TV secrets and pairing URI query strings.
    CHECK_EQ(redact_secrets("pin=482917"), std::string("pin=[redacted]"));
    CHECK_EQ(redact_secrets("{\"pairing_pin\":\"482917\"}"),
             std::string("{\"pairing_pin\":\"[redacted]\"}"));
    CHECK_EQ(redact_secrets("hmac=0123456789abcdef"), std::string("hmac=[redacted]"));
    CHECK_EQ(redact_secrets("signature=deadbeef"), std::string("signature=[redacted]"));
    CHECK_EQ(redact_secrets("nonce=9f8e7d6c5b4a39281716151413121110"),
             std::string("nonce=[redacted]"));
    CHECK_EQ(redact_secrets("{\"shared_secret\":\"aaaaaaaaaaaaaaaa\"}"),
             std::string("{\"shared_secret\":\"[redacted]\"}"));
    CHECK_EQ(redact_secrets("{\"shared_secret_hex\":\"abcd1234\"}"),
             std::string("{\"shared_secret_hex\":\"[redacted]\"}"));
    CHECK_EQ(redact_secrets("nonce_p=abcd1234 nonce_t=ef567890"),
             std::string("nonce_p=[redacted] nonce_t=[redacted]"));
    CHECK_EQ(redact_secrets("companion_key=secret123"), std::string("companion_key=[redacted]"));
    CHECK_EQ(redact_secrets("pk_p=abcdef012345 pk_t=fedcba543210"),
             std::string("pk_p=[redacted] pk_t=[redacted]"));
    CHECK_EQ(redact_secrets("openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917&fp=deadbeef01234567"),
             std::string("openxcloud-cast://v1?[redacted]"));
    CHECK_EQ(redact_secrets("uri=\"openxcloud-cast://v1?h=10.0.0.5&pin=123456\""),
             std::string("uri=\"openxcloud-cast://v1?[redacted]\""));
}

static void test_protocol() {
    using namespace diagnostics;
    JsonObject obj;
    std::string err;
    CHECK(parse_json_object("{\"id\":12,\"cmd\":\"ping\",\"ok\":true,\"n\":null,\"neg\":-7}", obj, err));
    CHECK_EQ(obj["id"].integer, int64_t(12));
    CHECK_EQ(obj["cmd"].str, std::string("ping"));
    CHECK(obj["ok"].boolean);
    CHECK(obj["n"].type == JsonValue::Type::Null);
    CHECK_EQ(obj["neg"].integer, int64_t(-7));

    CHECK(parse_json_object(" {\"v\":\"a\\\"b\\\\c\\n\\u0041\\u00e9\"} ", obj, err));
    CHECK_EQ(obj["v"].str, std::string("a\"b\\c\nA\xc3\xa9"));
    CHECK(!parse_json_object("{\"a\":[1]}", obj, err));
    CHECK_EQ(err, std::string("unsupported_value"));
    CHECK(!parse_json_object("{\"a\":{\"b\":1}}", obj, err));
    CHECK(!parse_json_object("{\"a\":1.5}", obj, err));
    CHECK(!parse_json_object("{\"a\":1} trailing", obj, err));
    CHECK(!parse_json_object("{\"a\":\"unterminated}", obj, err));
    CHECK(!parse_json_object("[1,2]", obj, err));
    CHECK(parse_json_object("{}", obj, err));

    CHECK_EQ(json_quote("a\"b\\c\n\x01"), std::string("\"a\\\"b\\\\c\\n\\u0001\""));
    CHECK_EQ(json_bool(true), std::string("true"));

    std::string buf = "abc";
    std::string line;
    CHECK(take_frame_line(buf, 10, line) == FrameStatus::NeedMore);
    buf += "\ndef";
    CHECK(take_frame_line(buf, 10, line) == FrameStatus::Line);
    CHECK_EQ(line, std::string("abc"));
    CHECK_EQ(buf, std::string("def"));
    buf += "\r\n";
    CHECK(take_frame_line(buf, 10, line) == FrameStatus::Line);
    CHECK_EQ(line, std::string("def"));
    CHECK(buf.empty());
    buf.assign(11, 'x');
    CHECK(take_frame_line(buf, 10, line) == FrameStatus::TooLarge);
    buf.assign(10, 'x');
    CHECK(take_frame_line(buf, 10, line) == FrameStatus::NeedMore);
    buf += "\n";
    CHECK(take_frame_line(buf, 10, line) == FrameStatus::Line);
    CHECK_EQ(line.size(), 10u);

    CHECK_EQ(base64_encode(nullptr, 0), std::string(""));
    const uint8_t f[] = {'f'};
    const uint8_t fo[] = {'f', 'o'};
    const uint8_t foo[] = {'f', 'o', 'o'};
    const uint8_t foob[] = {'f', 'o', 'o', 'b'};
    CHECK_EQ(base64_encode(f, 1), std::string("Zg=="));
    CHECK_EQ(base64_encode(fo, 2), std::string("Zm8="));
    CHECK_EQ(base64_encode(foo, 3), std::string("Zm9v"));
    CHECK_EQ(base64_encode(foob, 4), std::string("Zm9vYg=="));

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                0, 0, 0x07, 0x80, 0, 0, 0x04, 0x38, 8, 6, 0, 0, 0};
    int w = 0, h = 0;
    CHECK(png_dimensions(png, w, h));
    CHECK_EQ(w, 1920);
    CHECK_EQ(h, 1080);
    CHECK(!png_dimensions(std::vector<uint8_t>(png.begin(), png.begin() + 10), w, h));

    std::vector<uint8_t> rgba = {10, 20, 30, 40, 50, 60, 70, 80};
    auto bmp = encode_bmp_rgba(rgba.data(), 2, 1);
    CHECK_EQ(bmp.size(), size_t(54 + 8));
    CHECK(bmp[0] == 'B' && bmp[1] == 'M');
    CHECK_EQ(bmp[18], uint8_t(2));
    CHECK_EQ(bmp[22], uint8_t(1));
    CHECK_EQ(bmp[28], uint8_t(32));
    CHECK_EQ(bmp[54], uint8_t(30));  // B of first BGRA pixel
    CHECK_EQ(bmp[55], uint8_t(20));
    CHECK_EQ(bmp[56], uint8_t(10));
    CHECK_EQ(bmp[57], uint8_t(40));  // alpha preserved
    CHECK(encode_bmp_rgba(nullptr, 1, 1).empty());
    CHECK(encode_bmp_rgba(rgba.data(), 0, 1).empty());

    ports::DiagnosticState st;
    st.screen = "home";
    st.actions.push_back({"title:1", "A \"quoted\" game", "title", true, false});
    st.update.current_version = "0.2.1";
    st.update.latest_version = "0.2.10";
    st.update.release_url = "https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10";
    st.update.toast_visible = true;
    st.update.toast_text = "Update 0.2.10 available";
    st.settings.local_coop = 1;
    st.input.transport = "v2";
    st.input.aggregation = "shared_slot0";
    st.input.physical_pads = 2;
    st.input.local_coop = true;
    st.input.local_coop_requested = true;
    st.input.local_coop_effective = false;
    st.input.fallback_reason = "legacy_input_unavailable";
    st.stream.video_queue_overflows = 2;
    st.stream.video_queue_oversize = 1;
    st.stream.audio_queue_drops = 3;
    st.stream.resync_dropped_frames = 5;
    st.stream.resync_keyframe_requests = 2;
    st.stream.resync_keyframe_request_attempts = 5;
    std::string json = json_state(st);
    CHECK(json.find("\"screen\":\"home\"") != std::string::npos);
    CHECK(json.find("\"id\":\"title:1\"") != std::string::npos);
    CHECK(json.find("A \\\"quoted\\\" game") != std::string::npos);
    CHECK(json.find("\"capabilities\":[") != std::string::npos);
    CHECK(json.find("\"stats\":{") != std::string::npos);
    CHECK(json.find("\"video_queue_overflows\":2") != std::string::npos);
    CHECK(json.find("\"video_queue_oversize\":1") != std::string::npos);
    CHECK(json.find("\"audio_queue_drops\":3") != std::string::npos);
    CHECK(json.find("\"resync_dropped_frames\":5") != std::string::npos);
    CHECK(json.find("\"resync_keyframe_requests\":2") != std::string::npos);
    CHECK(json.find("\"resync_keyframe_request_attempts\":5") != std::string::npos);
    CHECK(json.find("auto_update_check") == std::string::npos);
    CHECK(json.find("\"update\":{") != std::string::npos);
    CHECK(json.find("\"dialog\":\"none\"") != std::string::npos);
    CHECK(json.find("\"latest_version\":\"0.2.10\"") != std::string::npos);
    CHECK(json.find("\"release_url\":\"https://github.com/batjeciftci/openxcloud/releases/tag/v0.2.10\"") !=
          std::string::npos);
    CHECK(json.find("\"toast_visible\":true") != std::string::npos);
    CHECK(json.find("\"local_coop\":1") != std::string::npos);
    CHECK(json.find("\"transport\":\"v2\"") != std::string::npos);
    CHECK(json.find("\"aggregation\":\"shared_slot0\"") != std::string::npos);
    CHECK(json.find("\"physical_pads\":2") != std::string::npos);
    CHECK(json.find("\"local_coop_requested\":true") != std::string::npos);
    CHECK(json.find("\"local_coop_effective\":false") != std::string::npos);
    CHECK(json.find("\"fallback_reason\":\"legacy_input_unavailable\"") != std::string::npos);
    CHECK(json.find("local_coop_active") == std::string::npos);
}

static void test_ring() {
    using namespace diagnostics;
    DiagnosticLogRing ring(3, 64);
    for (int i = 1; i <= 5; i++) ring.add("time", i % 2 ? "info" : "warn", i == 2 ? "tagx" : "main",
                                          "message " + std::to_string(i));
    CHECK_EQ(ring.size(), 3u);
    CHECK_EQ(ring.latest_seq(), 5u);
    LogQuery q;
    auto all = ring.query(q);
    CHECK_EQ(all.size(), 3u);
    CHECK_EQ(all[0].seq, 3u);
    CHECK_EQ(all[2].seq, 5u);
    q.since = 3;
    auto after = ring.query(q);
    CHECK_EQ(after.size(), 2u);
    CHECK_EQ(after[0].seq, 4u);
    q = {};
    q.level = "warn";
    auto warns = ring.query(q);
    CHECK_EQ(warns.size(), 1u);
    CHECK_EQ(warns[0].seq, 4u);
    q = {};
    q.tag = "tagx";
    CHECK(ring.query(q).empty());  // seq 2 evicted from capacity 3
    q = {};
    q.contains = "5";
    auto found = ring.query(q);
    CHECK_EQ(found.size(), 1u);
    CHECK_EQ(found[0].seq, 5u);
    q = {};
    q.limit = 0;
    CHECK_EQ(ring.query(q).size(), 1u);
    q.limit = 9999;
    CHECK_EQ(ring.query(q).size(), 3u);

    DiagnosticLogRing bounded(2, 64);
    uint64_t seq = bounded.add("t", "info", "tag", "token=SECRET email=a@b.com " + std::string(200, 'x'));
    CHECK_EQ(seq, 1u);
    auto recs = bounded.query({});
    CHECK_EQ(recs.size(), 1u);
    CHECK(recs[0].message.find("SECRET") == std::string::npos);
    CHECK(recs[0].message.find("a@b.com") == std::string::npos);
    CHECK(recs[0].message.size() <= 64u);
}

static void test_actions() {
    using namespace application;
    UiActInput in;
    in.action = "up";
    auto up = validate_ui_act(in);
    CHECK(up.ok());
    CHECK(to_ui_action(up->kind) == UiAction::Up);
    CHECK(is_remote_action(up->kind));
    in.action = "menu";
    CHECK(to_ui_action(validate_ui_act(in)->kind) == UiAction::Menu);
    in.action = "page_down";
    CHECK(to_ui_action(validate_ui_act(in)->kind) == UiAction::PageDown);
    in.action = "bogus";
    auto bad = validate_ui_act(in);
    CHECK(!bad.ok());
    CHECK_EQ(bad.error().code, std::string("diag.invalid_action"));

    in = {};
    in.action = "up";
    in.has_value = true;
    in.value = "x";
    auto extra = validate_ui_act(in);
    CHECK(!extra.ok());
    CHECK_EQ(extra.error().code, std::string("diag.unexpected_field"));

    in = {};
    in.action = "tab";
    in.has_value = true;
    in.value = "settings";
    auto tab = validate_ui_act(in);
    CHECK(tab.ok());
    CHECK_EQ(tab->index, 2);
    CHECK_EQ(to_ui_action(tab->kind), UiAction::None);
    CHECK(!is_remote_action(tab->kind));
    in.value = "nope";
    CHECK(!validate_ui_act(in).ok());
    in.has_value = false;
    auto missing = validate_ui_act(in);
    CHECK(!missing.ok());
    CHECK_EQ(missing.error().code, std::string("diag.missing_value"));

    in = {};
    in.action = "tab";
    in.has_value = true;
    in.value = "library";
    auto library_tab = validate_ui_act(in);
    CHECK(library_tab.ok());
    CHECK_EQ(library_tab->index, 3);

    in = {};
    in.action = "filter";
    in.has_value = true;
    in.value = "free_to_play";
    auto filter = validate_ui_act(in);
    CHECK(filter.ok());
    CHECK_EQ(filter->index, 4);
    in.value = "cloud";
    auto cloud_filter = validate_ui_act(in);
    CHECK(cloud_filter.ok());
    CHECK_EQ(cloud_filter->index, 3);
    in.value = "cloud_gaming";
    auto cloud_alias = validate_ui_act(in);
    CHECK(cloud_alias.ok());
    CHECK_EQ(cloud_alias->index, 3);

    in = {};
    in.action = "pointer_move";
    in.has_x = true;
    in.x = 1919;
    in.has_y = true;
    in.y = 1079;
    CHECK(validate_ui_act(in).ok());
    in.x = 1920;
    auto oob = validate_ui_act(in);
    CHECK(!oob.ok());
    CHECK_EQ(oob.error().code, std::string("diag.out_of_bounds"));
    in.x = -1;
    CHECK_EQ(validate_ui_act(in).error().code, std::string("diag.out_of_bounds"));
    in.x = 10;
    in.y = 1080;
    CHECK_EQ(validate_ui_act(in).error().code, std::string("diag.out_of_bounds"));
    in.y = 10;
    in.has_y = false;
    auto nocoord = validate_ui_act(in);
    CHECK(!nocoord.ok());
    CHECK_EQ(nocoord.error().code, std::string("diag.missing_coordinates"));

    in = {};
    in.action = "tab";
    in.has_value = true;
    in.value = "cloud";
    in.has_x = true;
    in.x = 1;
    CHECK_EQ(validate_ui_act(in).error().code, std::string("diag.unexpected_field"));

    DriverLease lease;
    CHECK(lease.acquire("a", "tok1", 1000, 5000));
    CHECK(lease.active(1000));
    CHECK(lease.validate("tok1", 5999));
    CHECK(!lease.validate("tok1", 6000));
    CHECK(!lease.acquire("b", "tok2", 1001, 5000));
    CHECK(lease.acquire("a", "tok1", 1001, 5000));  // same token refreshes
    CHECK(!lease.validate("tok2", 1001));
    CHECK(lease.acquire("b", "tok2", 7000, 1000));   // expired lease can be reacquired
    CHECK(lease.validate("tok2", 7999));
    CHECK(!lease.touch("tok1", 7001));
    CHECK(lease.touch("tok2", 7001, 1000));
    CHECK(lease.validate("tok2", 7999));
    lease.release("tok1");
    CHECK(lease.validate("tok2", 7002));
    lease.release("tok2");
    CHECK(!lease.active(7002));
    CHECK_EQ(clamp_lease_ttl_ms(0), kLeaseMinTtlMs);
    CHECK_EQ(clamp_lease_ttl_ms(999999), kLeaseMaxTtlMs);

    ActionRateLimiter limiter(100);
    CHECK(limiter.allow(1000));
    CHECK(!limiter.allow(1050));
    CHECK_EQ(limiter.retry_after_ms(1050), int64_t(50));
    CHECK(!limiter.allow(1099));
    CHECK(limiter.allow(1100));
    CHECK(!limiter.allow(1050));
    limiter.reset();
    CHECK(limiter.allow(1100));
}

namespace {

struct TestClient {
    int fd = -1;
    std::string buffer;
};

int connect_socket(const std::string &path) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool send_all(int fd, const std::string &data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, 0);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

bool read_response(TestClient &client, int timeout_ms, std::string &line) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        size_t nl = client.buffer.find('\n');
        if (nl != std::string::npos) {
            line = client.buffer.substr(0, nl);
            client.buffer.erase(0, nl + 1);
            return true;
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        int remain = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd pfd{client.fd, POLLIN, 0};
        int pr = ::poll(&pfd, 1, remain);
        if (pr <= 0) continue;
        char buf[65536];
        ssize_t n = ::recv(client.fd, buf, sizeof buf, 0);
        if (n <= 0) return false;
        client.buffer.append(buf, static_cast<size_t>(n));
    }
}

bool call(TestClient &client, const std::string &request, std::string &response) {
    if (!send_all(client.fd, request + "\n")) return false;
    return read_response(client, 4000, response);
}

bool parse_flat(const std::string &line, diagnostics::JsonObject &obj) {
    std::string err;
    return diagnostics::parse_json_object(line, obj, err);
}

}  // namespace

static void test_local_socket() {
    using namespace diagnostics;
    const std::string path = "/tmp/xc-diag-test-" + std::to_string(static_cast<long long>(getpid())) + ".sock";
    ::unlink(path.c_str());
    LocalDiagnosticsOptions opts;
    opts.socket_path = path;
    opts.ring_capacity = 16;
    opts.max_message_bytes = 256;
    opts.max_frame_bytes = 512;
    opts.main_task_timeout_ms = 200;
    opts.full_screenshot_timeout_ms = 500;
    opts.action_min_interval_ms = 60000;

    std::atomic<int> inject_count{0};
    std::atomic<int> panic_count{0};
    std::atomic<int> clear_count{0};
    application::UiAct last_act;
    std::mutex act_mutex;
    ports::DiagnosticState state;
    state.screen = "home";
    state.idle = true;
    state.error_message = "failed for user@example.com token=SECRET";
    state.actions.push_back({"title:1", "Game One", "title", true, false});

    DiagnosticHooks hooks;
    hooks.get_state = [&] { return state; };
    hooks.request_ui_screenshot = [](std::function<void(DiagnosticImage, std::string)> done) {
        DiagnosticImage img;
        img.mode = "ui";
        img.mime = "image/bmp";
        img.width = 1;
        img.height = 1;
        img.bytes = {1, 2, 3};
        done(std::move(img), "");
    };
    hooks.capture_full_screenshot = [](std::string &error) {
        (void)error;
        DiagnosticImage img;
        img.mode = "full";
        img.mime = "image/png";
        img.width = 1920;
        img.height = 1080;
        img.bytes = {0x89, 'P', 'N', 'G'};
        return img;
    };
    hooks.panic = [&] { panic_count++; };
    hooks.inject = [&](const application::UiAct &act) {
        inject_count++;
        std::lock_guard<std::mutex> lock(act_mutex);
        last_act = act;
        return true;
    };
    hooks.clear_input = [&] { clear_count++; };

    LocalDiagnostics diag(std::move(opts), std::move(hooks));
    std::string err;
    CHECK(diag.start(&err));
    CHECK(diag.running());
    CHECK(err.empty());

    std::atomic<bool> pump_stop{false};
    std::thread pump([&] {
        while (!pump_stop.load()) {
            diag.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    TestClient client;
    client.fd = connect_socket(path);
    CHECK(client.fd >= 0);
    std::string resp;
    JsonObject obj;

    CHECK(call(client, "{\"id\":1,\"cmd\":\"ping\"}", resp));
    CHECK(resp.find("\"pong\":true") != std::string::npos);
    CHECK(resp.find("\"protocol\":1") != std::string::npos);

    // Two frames in one send are answered in order.
    CHECK(send_all(client.fd, "{\"id\":2,\"cmd\":\"marker\",\"name\":\"one\"}\n{\"id\":3,\"cmd\":\"marker\",\"name\":\"two\"}\n"));
    std::string r2, r3;
    CHECK(read_response(client, 2000, r2));
    CHECK(read_response(client, 2000, r3));
    CHECK(parse_flat(r2, obj));
    CHECK_EQ(obj["id"].integer, int64_t(2));
    uint64_t seq_one = static_cast<uint64_t>(obj["seq"].integer);
    CHECK(parse_flat(r3, obj));
    CHECK_EQ(obj["id"].integer, int64_t(3));
    CHECK(obj["seq"].integer > static_cast<int64_t>(seq_one));

    // Malformed / unknown / extra fields are rejected with bounded errors.
    CHECK(call(client, "{bad json", resp));
    CHECK(resp.find("\"error\":\"invalid_json\"") != std::string::npos);
    CHECK(call(client, "{\"id\":4,\"cmd\":\"nope\"}", resp));
    CHECK(resp.find("\"error\":\"unknown_command\"") != std::string::npos);
    CHECK(call(client, "{\"id\":5,\"cmd\":\"ping\",\"extra\":1}", resp));
    CHECK(resp.find("\"error\":\"unknown_field\"") != std::string::npos);

    // Structured logs redact secrets and respect capacity/limits.
    diag.record_log(ports::LogLevel::Info, "auth", "token=SECRET123 email=user@example.com 192.168.1.20");
    diag.record_event({"error", "login", "failed for user@example.com"});
    CHECK(call(client, "{\"id\":6,\"cmd\":\"logs\",\"since\":0,\"limit\":50}", resp));
    CHECK(resp.find("SECRET123") == std::string::npos);
    CHECK(resp.find("user@example.com") == std::string::npos);
    CHECK(resp.find("192.168.1.20") == std::string::npos);
    CHECK(resp.find("[redacted]") != std::string::npos);
    CHECK(resp.find("\"latest\":") != std::string::npos);
    CHECK(call(client, "{\"id\":7,\"cmd\":\"logs\",\"limit\":-1}", resp));
    CHECK(resp.find("\"error\":\"invalid_value\"") != std::string::npos);
    CHECK(call(client, "{\"id\":8,\"cmd\":\"logs\",\"level\":\"debug\",\"grep\":\"user\",\"limit\":5}", resp));
    CHECK(resp.find("\"logs\":[]") != std::string::npos);

    // State snapshot is sanitized and marked idle on the settled screen.
    CHECK(call(client, "{\"id\":9,\"cmd\":\"state\"}", resp));
    CHECK(resp.find("\"screen\":\"home\"") != std::string::npos);
    CHECK(resp.find("\"idle\":true") != std::string::npos);
    CHECK(resp.find("user@example.com") == std::string::npos);
    CHECK(resp.find("SECRET") == std::string::npos);
    CHECK(resp.find("[redacted-email]") != std::string::npos);

    // Screenshots (UI BMP + full composite passthrough).
    CHECK(call(client, "{\"id\":10,\"cmd\":\"screenshot\",\"mode\":\"ui\"}", resp));
    CHECK(resp.find("\"mime\":\"image/bmp\"") != std::string::npos);
    CHECK(resp.find("\"data_b64\":\"AQID\"") != std::string::npos);
    CHECK(call(client, "{\"id\":11,\"cmd\":\"screenshot\",\"mode\":\"full\"}", resp));
    CHECK(resp.find("\"mime\":\"image/png\"") != std::string::npos);
    CHECK(call(client, "{\"id\":12,\"cmd\":\"screenshot\",\"mode\":\"bogus\"}", resp));
    CHECK(resp.find("\"error\":\"invalid_value\"") != std::string::npos);

    // UI automation contract: allow-list, bounds, lease, rate limiting.
    CHECK(call(client, "{\"id\":13,\"cmd\":\"act\",\"action\":\"up\"}", resp));
    CHECK(resp.find("\"accepted\":true") != std::string::npos);
    CHECK_EQ(inject_count.load(), 1);
    {
        std::lock_guard<std::mutex> lock(act_mutex);
        CHECK(last_act.kind == application::UiActKind::Up);
    }
    CHECK(call(client, "{\"id\":14,\"cmd\":\"act\",\"action\":\"down\"}", resp));
    CHECK(resp.find("\"error\":\"rate_limited\"") != std::string::npos);
    CHECK(resp.find("\"retry_ms\":") != std::string::npos);
    CHECK(call(client, "{\"id\":15,\"cmd\":\"act\",\"action\":\"bogus\"}", resp));
    CHECK(resp.find("\"error\":\"diag.invalid_action\"") != std::string::npos);
    CHECK(call(client, "{\"id\":16,\"cmd\":\"act\",\"action\":\"pointer_move\",\"x\":1920,\"y\":10}", resp));
    CHECK(resp.find("\"error\":\"diag.out_of_bounds\"") != std::string::npos);
    CHECK(call(client, "{\"id\":17,\"cmd\":\"ui\",\"op\":\"act\",\"action\":\"tab\",\"value\":\"settings\"}", resp));
    CHECK(resp.find("\"error\":\"rate_limited\"") != std::string::npos);

    CHECK(call(client, "{\"id\":18,\"cmd\":\"lock\",\"owner\":\"worker-a\"}", resp));
    CHECK(parse_flat(resp, obj));
    std::string lease = obj["lease"].str;
    CHECK(!lease.empty());
    CHECK(call(client, "{\"id\":19,\"cmd\":\"lock\",\"owner\":\"worker-b\"}", resp));
    CHECK(resp.find("\"error\":\"lease_busy\"") != std::string::npos);
    CHECK(call(client, "{\"id\":20,\"cmd\":\"act\",\"action\":\"tab\",\"value\":\"settings\"}", resp));
    CHECK(resp.find("\"error\":\"lease_busy\"") != std::string::npos);
    CHECK(call(client, "{\"id\":21,\"cmd\":\"act\",\"action\":\"tab\",\"value\":\"bad\",\"lease\":\"" + lease + "\"}", resp));
    CHECK(resp.find("\"error\":\"diag.invalid_value\"") != std::string::npos);
    CHECK(call(client, "{\"id\":22,\"cmd\":\"unlock\",\"lease\":\"wrong\"}", resp));
    CHECK(resp.find("\"error\":\"lease_mismatch\"") != std::string::npos);
    CHECK(call(client, "{\"id\":23,\"cmd\":\"unlock\",\"lease\":\"" + lease + "\"}", resp));
    CHECK(resp.find("\"released\":true") != std::string::npos);

    // Panic clears queued input/lease and latches actions until resume.
    CHECK(call(client, "{\"id\":24,\"cmd\":\"panic\"}", resp));
    CHECK(resp.find("\"panic\":true") != std::string::npos);
    CHECK_EQ(panic_count.load(), 1);
    CHECK_EQ(clear_count.load(), 1);
    CHECK(call(client, "{\"id\":25,\"cmd\":\"act\",\"action\":\"up\"}", resp));
    CHECK(resp.find("\"error\":\"panic_active\"") != std::string::npos);
    CHECK(call(client, "{\"id\":26,\"cmd\":\"resume\"}", resp));
    CHECK(resp.find("\"panic\":false") != std::string::npos);
    CHECK(call(client, "{\"id\":27,\"cmd\":\"act\",\"action\":\"bogus\"}", resp));
    CHECK(resp.find("\"error\":\"diag.invalid_action\"") != std::string::npos);

    // Oversized frame is rejected and the connection closes.
    TestClient big;
    big.fd = connect_socket(path);
    CHECK(big.fd >= 0);
    std::string huge = "{\"id\":99,\"cmd\":\"ping\",\"pad\":\"" + std::string(600, 'x') + "\"}\n";
    CHECK(send_all(big.fd, huge));
    CHECK(read_response(big, 2000, resp));
    CHECK(resp.find("\"error\":\"frame_too_large\"") != std::string::npos);
    ::close(big.fd);

    // Timeout: stop pumping the main thread; state requests fail bounded by main_task_timeout_ms.
    pump_stop.store(true);
    pump.join();
    TestClient slow;
    slow.fd = connect_socket(path);
    CHECK(slow.fd >= 0);
    auto t0 = std::chrono::steady_clock::now();
    CHECK(call(slow, "{\"id\":28,\"cmd\":\"state\"}", resp));
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(resp.find("\"error\":\"timeout\"") != std::string::npos);
    CHECK(elapsed >= 150 && elapsed < 2000);

    ::close(slow.fd);
    ::close(client.fd);
    diag.stop();
    CHECK(!diag.running());
    CHECK(::access(path.c_str(), F_OK) != 0);
}

static void test_wake_callback_clear_race() {
    using namespace diagnostics;
    const std::string path = "/tmp/xc-diag-wake-test-" + std::to_string(static_cast<long long>(getpid())) + ".sock";
    ::unlink(path.c_str());
    LocalDiagnosticsOptions opts;
    opts.socket_path = path;
    opts.main_task_timeout_ms = 2000;

    ports::DiagnosticState state;
    state.screen = "home";
    state.idle = true;
    DiagnosticHooks hooks;
    hooks.get_state = [&] { return state; };

    LocalDiagnostics diag(std::move(opts), std::move(hooks));
    std::atomic<int> wake_calls{0};
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool entered = false;
    bool release = false;
    diag.set_wake_callback([&] {
        {
            std::lock_guard<std::mutex> lock(gate_mutex);
            wake_calls.fetch_add(1);
            entered = true;
        }
        gate_cv.notify_all();
        std::unique_lock<std::mutex> lock(gate_mutex);
        gate_cv.wait(lock, [&] { return release; });
    });

    std::string err;
    CHECK(diag.start(&err));
    TestClient client;
    client.fd = connect_socket(path);
    CHECK(client.fd >= 0);
    // A state request enters enqueue_main on the server thread and invokes the wake callback.
    CHECK(send_all(client.fd, "{\"id\":1,\"cmd\":\"state\"}\n"));
    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        CHECK(gate_cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
    }
    CHECK_EQ(wake_calls.load(), 1);

    // Clearing the callback synchronizes with the in-flight invocation: it must not return
    // until the already-copied callback finishes.
    std::atomic<bool> clear_started{false};
    std::atomic<bool> clear_done{false};
    std::thread clearer([&] {
        clear_started.store(true);
        diag.set_wake_callback({});
        clear_done.store(true);
    });
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!clear_started.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(clear_started.load());
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(!clear_done.load());
    {
        std::lock_guard<std::mutex> lock(gate_mutex);
        release = true;
    }
    gate_cv.notify_all();
    clearer.join();
    CHECK(clear_done.load());
    CHECK_EQ(wake_calls.load(), 1);

    std::atomic<bool> pump_stop{false};
    std::thread pump([&] {
        while (!pump_stop.load()) {
            diag.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    std::string resp;
    CHECK(read_response(client, 2000, resp));
    CHECK(resp.find("\"screen\":\"home\"") != std::string::npos);
    // After clear, no further wake callback runs.
    CHECK(send_all(client.fd, "{\"id\":2,\"cmd\":\"state\"}\n"));
    CHECK(read_response(client, 2000, resp));
    CHECK_EQ(wake_calls.load(), 1);

    // Installing a fresh callback after clearing works normally.
    std::atomic<int> wake2{0};
    diag.set_wake_callback([&] { wake2.fetch_add(1); });
    CHECK(send_all(client.fd, "{\"id\":3,\"cmd\":\"state\"}\n"));
    CHECK(read_response(client, 2000, resp));
    CHECK_EQ(wake2.load(), 1);

    pump_stop.store(true);
    pump.join();
    ::close(client.fd);
    diag.stop();
    CHECK(!diag.running());
}

int main() {
    test_redaction();
    test_protocol();
    test_ring();
    test_actions();
    test_local_socket();
    test_wake_callback_clear_race();
    if (g_fail) {
        fprintf(stderr, "%d/%d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("diagnostics: %d checks passed\n", g_checks);
    return 0;
}
