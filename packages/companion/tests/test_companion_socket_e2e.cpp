// Exhaustive real POSIX loopback (127.0.0.1:0) + real OpenSSL E2E tests for Wireless Phone Controller:
//   1. Discovery E2E (UDP Discover -> unicast DiscoverReply, zero PII)
//   2. Full X25519 + PIN Pairing E2E (incl. QR fp MITM abort + 0600 mode check)
//   3. Brute-Force Lockout E2E over real TCP (5 bad PINs -> LockedOut -> +31s clock -> rotated PIN)
//   4. Tampered HMAC & tampered payload rejection + legacy cast_* -> Unsupported E2E over real TCP
//   5. Replay rejection E2E over real TCP (exact raw frame replay + reboot persistence)
//   6. Oversized (5000 B no newline), embedded NUL & invalid JSON DoS resilience E2E
//   7. Slowloris concurrent client resilience & idle timeout E2E
//   8. Background Pause/Resume, /proc/self/fd leak check & < 100 ms stop E2E
//   9. Unpair / Sign-Out wipe E2E (conf/companion.json deleted + immediate Unauthorized)
//  10. 1-click TV approval, anti-spam, fast shutdown & Wireless Phone Controller "OXCI" UDP E2E
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "companion_crypto.hpp"
#include "companion_store.hpp"
#include "companion_wire.hpp"
#include "posix_companion_service.hpp"
#include "file_storage.hpp"
#include "application/companion_protocol.hpp"
#include "ports/clock_port.hpp"

using namespace xs;
using namespace xs::companion;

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

namespace {

// Thread-safe controllable clock (zero 64-bit atomics; mutex-guarded).
class MockClock : public ports::ClockPort {
public:
    MockClock(int64_t mono_ms, int64_t unix_s) : mono_ms_(mono_ms), unix_s_(unix_s) {}

    int64_t monotonic_ms() override {
        std::lock_guard<std::mutex> lock(m_);
        return mono_ms_;
    }
    double unix_seconds() override {
        std::lock_guard<std::mutex> lock(m_);
        return static_cast<double>(unix_s_);
    }
    void sleep_ms(int ms) override { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

    void advance_ms(int64_t delta_ms) {
        std::lock_guard<std::mutex> lock(m_);
        mono_ms_ += delta_ms;
        unix_s_ += delta_ms / 1000;
    }

private:
    std::mutex m_;
    int64_t mono_ms_ = 0;
    int64_t unix_s_ = 0;
};

struct TempDir {
    std::string path;
    explicit TempDir(const char *tag) {
        std::string tmpl = std::string("/tmp/xc-comp-e2e-") + tag + "-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char *d = ::mkdtemp(buf.data());
        if (d) path = d;
    }
    ~TempDir() {
        if (path.empty()) return;
        ::unlink((path + "/companion.json").c_str());
        ::unlink((path + "/companion.json.tmp").c_str());
        ::rmdir(path.c_str());
    }
};

struct MainPump {
    PosixCompanionService &svc;
    std::atomic<bool> stop{false};
    std::thread thread;
    explicit MainPump(PosixCompanionService &s) : svc(s) {
        thread = std::thread([this] {
            while (!stop.load(std::memory_order_acquire)) {
                svc.poll_main();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            svc.poll_main();
        });
    }
    ~MainPump() {
        stop.store(true, std::memory_order_release);
        if (thread.joinable()) thread.join();
    }
};

int connect_loopback(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool send_raw(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

bool recv_line_timeout(int fd, int timeout_ms, std::string &line_out) {
    line_out.clear();
    std::string buf;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        auto nl = buf.find('\n');
        if (nl != std::string::npos) {
            line_out = buf.substr(0, nl);
            return true;
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        int rem = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd pfd{fd, POLLIN, 0};
        int pr = ::poll(&pfd, 1, std::max(1, rem));
        if (pr <= 0) continue;
        char tmp[4096];
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) return false;
        buf.append(tmp, static_cast<size_t>(n));
    }
}

int count_open_fds() {
    DIR *d = ::opendir("/proc/self/fd");
    if (!d) return -1;
    int count = 0;
    while (::readdir(d) != nullptr) ++count;
    ::closedir(d);
    return count;
}

ports::CompanionConfig loopback_config(const std::string &label = "OpenXCloud TV (Loopback)") {
    ports::CompanionConfig cfg;
    cfg.bind_host = "127.0.0.1";
    cfg.udp_port = 0;
    cfg.tcp_port = 0;
    cfg.tv_label = label;
    cfg.device_label = "Android Phone";
    cfg.capabilities = caps::kController;
    cfg.client_idle_timeout_ms = 3000;
    cfg.main_dispatch_timeout_ms = 1500;
    return cfg;
}

ports::CompanionReceiverHandler default_ready_handler(std::atomic<int> *status_count = nullptr) {
    ports::CompanionReceiverHandler h;
    h.get_status = [status_count]() {
        if (status_count) status_count->fetch_add(1, std::memory_order_relaxed);
        TvStatusSnapshot st;
        st.signed_in = true;
        st.busy = false;
        st.active_session = false;
        return st;
    };
    return h;
}

}  // namespace

// 1. Discovery E2E: UDP Discover -> unicast DiscoverReply, verifies bound port, caps & zero PII.
static void test_e2e_discovery() {
    TempDir rx_dir("disc-rx"), tx_dir("disc-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(10000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);

    std::string err;
    CHECK(rx.start_receiver(loopback_config("OpenXCloud TV (webOS)"), default_ready_handler(), &err));
    CHECK(rx.running());
    CHECK(rx.bound_udp_port() != 0);
    CHECK(rx.bound_tcp_port() != 0);

    auto found = tx.discover_tvs(300, "127.0.0.1", rx.bound_udp_port());
    CHECK_EQ(found.size(), size_t{1});
    if (!found.empty()) {
        CHECK(is_valid_id(found[0].tv_id));
        CHECK_EQ(found[0].label, std::string("OpenXCloud TV (webOS)"));
        CHECK_EQ(found[0].host, std::string("127.0.0.1"));
        CHECK_EQ(found[0].tcp_port, rx.bound_tcp_port());
        CHECK_EQ(found[0].caps, caps::kController);
        CHECK(!found[0].pairing_open);
    }

    // Open pairing modal -> pairing_open flips to true in raw UDP reply, with zero PII keys.
    auto pin_info = rx.open_pairing();
    CHECK(pin_info.active);
    int raw_udp = ::socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(raw_udp >= 0);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(rx.bound_udp_port());
    ::inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
    const std::string probe = encode_discover();
    CHECK(::sendto(raw_udp, probe.data(), probe.size(), 0,
                   reinterpret_cast<sockaddr *>(&dst), sizeof(dst)) > 0);
    pollfd pfd{raw_udp, POLLIN, 0};
    CHECK(::poll(&pfd, 1, 1000) > 0);
    char reply_buf[1024] = {};
    ssize_t n = ::recvfrom(raw_udp, reply_buf, sizeof(reply_buf) - 1, 0, nullptr, nullptr);
    ::close(raw_udp);
    CHECK(n > 0);
    std::string raw_reply(reply_buf, static_cast<size_t>(n));
    CHECK(raw_reply.find("\"pairing_open\":true") != std::string::npos);
    CHECK(raw_reply.find("pin") == std::string::npos);
    CHECK(raw_reply.find("token") == std::string::npos);
    CHECK(raw_reply.find("email") == std::string::npos);
    CHECK(raw_reply.find("gamertag") == std::string::npos);
    CHECK(raw_reply.find("shared_secret") == std::string::npos);

    // UDP discovery rate-limiter (<= 10 replies/sec burst cap).
    {
        int flood = ::socket(AF_INET, SOCK_DGRAM, 0);
        CHECK(flood >= 0);
        for (int i = 0; i < 20; ++i) {
            (void)::sendto(flood, probe.data(), probe.size(), 0,
                           reinterpret_cast<sockaddr *>(&dst), sizeof(dst));
        }
        int replies = 0;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(120);
        while (std::chrono::steady_clock::now() < deadline) {
            pollfd rpfd{flood, POLLIN, 0};
            if (::poll(&rpfd, 1, 20) > 0 && (rpfd.revents & POLLIN)) {
                char tmp[1024];
                if (::recvfrom(flood, tmp, sizeof(tmp), 0, nullptr, nullptr) > 0) ++replies;
            }
        }
        ::close(flood);
        CHECK(replies >= 1 && replies <= kDiscoveryRateLimitPerSec + 1);
    }

    rx.stop();
}

// 2. Full X25519 + PIN Pairing E2E + QR fp MITM abort + 0600 file permission check.
static void test_e2e_pairing_and_mitm_and_perms() {
    TempDir rx_dir("pair-rx"), tx_dir("pair-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(20000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(loopback_config(), default_ready_handler()));
    MainPump pump(rx);

    const auto info = rx.open_pairing();
    CHECK(info.active);
    CHECK(is_valid_pin(info.pin));
    CHECK(is_valid_fingerprint(info.fingerprint));

    // MITM simulation: wrong QR fingerprint MUST abort before PairConfirm and leave TV unpaired.
    std::string bad_fp = info.fingerprint;
    bad_fp[0] = (bad_fp[0] == 'a') ? 'b' : 'a';
    auto mitm = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info.pin, bad_fp, "Phone");
    CHECK(!mitm.ok());
    CHECK_EQ(mitm.error().code, std::string("fingerprint_mismatch"));
    CHECK(rx.paired_peers().empty());
    CHECK(tx.paired_tvs().empty());

    // Real pairing with valid QR fingerprint succeeds end-to-end.
    auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info.pin, info.fingerprint,
                                  "Pixel Phone");
    CHECK(paired.ok());
    if (paired.ok()) {
        CHECK_EQ(paired->tv_id, info.tv_id);
        CHECK_EQ(paired->tcp_port, rx.bound_tcp_port());
        CHECK(is_valid_key_hex(paired->shared_secret_hex));
    }
    CHECK_EQ(rx.paired_peers().size(), size_t{1});
    CHECK_EQ(tx.paired_tvs().size(), size_t{1});

    // Verify 0600 file permissions on BOTH receiver and sender conf/companion.json!
    struct stat rx_st {}, tx_st {};
    CHECK_EQ(::stat((rx_dir.path + "/companion.json").c_str(), &rx_st), 0);
    CHECK_EQ(static_cast<int>(rx_st.st_mode & 0777), 0600);
    CHECK_EQ(::stat((tx_dir.path + "/companion.json").c_str(), &tx_st), 0);
    CHECK_EQ(static_cast<int>(tx_st.st_mode & 0777), 0600);

    // Authenticated Status RPC works over real TCP with the paired secret.
    auto status = tx.query_status(info.tv_id);
    CHECK(status.ok());
    if (status.ok()) {
        CHECK(status->signed_in);
        CHECK_EQ(status->tv_id, info.tv_id);
    }

    rx.stop();
}

// 3. Brute-Force Lockout E2E over real TCP.
static void test_e2e_bruteforce_lockout() {
    TempDir rx_dir("lock-rx"), tx_dir("lock-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(30000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(loopback_config(), default_ready_handler()));

    const auto initial = rx.open_pairing();
    const std::string wrong_pin = (initial.pin == "000000") ? "111111" : "000000";

    for (int i = 0; i < 4; ++i) {
        auto r = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), wrong_pin, "", "Attacker");
        CHECK(!r.ok());
        CHECK_EQ(r.error().code, std::string("auth_failed"));
    }
    // 5th bad PIN triggers lockout + PIN rotation.
    auto fifth = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), wrong_pin, "", "Attacker");
    CHECK(!fifth.ok());
    CHECK_EQ(fifth.error().code, std::string("locked_out"));

    const auto rotated = rx.pairing_info();
    CHECK(rotated.locked_out);
    CHECK(rotated.pin != initial.pin);

    // 6th attempt with the rotated (correct!) PIN during lockout returns locked_out.
    auto sixth = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), rotated.pin, rotated.fingerprint,
                                 "Owner");
    CHECK(!sixth.ok());
    CHECK_EQ(sixth.error().code, std::string("locked_out"));

    // Advance mock clock 31s -> old PIN fails, rotated PIN succeeds!
    clk.advance_ms(31000);
    auto old_try = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), initial.pin, "", "Owner");
    CHECK(!old_try.ok());
    CHECK_EQ(old_try.error().code, std::string("auth_failed"));

    auto good_try = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), rotated.pin,
                                    rotated.fingerprint, "Owner");
    CHECK(good_try.ok());
    rx.stop();
}

// 4 & 5. Tampered HMAC rejection + legacy cast_* -> Unsupported + Replay rejection E2E over real TCP.
static void test_e2e_tamper_and_replay() {
    TempDir rx_dir("tamper-rx"), tx_dir("tamper-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(40000, 1798573260);
    std::atomic<int> status_count{0};

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(loopback_config(), default_ready_handler(&status_count)));
    MainPump pump(rx);

    const auto info = rx.open_pairing();
    auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info.pin, info.fingerprint);
    CHECK(paired.ok());
    const auto peers = rx.paired_peers();
    CHECK_EQ(peers.size(), size_t{1});

    const CryptoOps crypto = openssl_crypto_ops();
    AuthEnvelope valid_env;
    valid_env.version = kProtocolVersion;
    valid_env.type = MessageType::Status;
    valid_env.device_id = peers[0].device_id;
    valid_env.ts = 1798573260;
    valid_env.seq = 1;
    valid_env.nonce = "0102030405060708090a0b0c0d0e0f10";
    CHECK(sign_envelope(crypto, paired->shared_secret_hex, valid_env));
    const std::string valid_wire = encode_auth_envelope(valid_env) + "\n";

    // 4a. Flip 1 hex char in hmac -> Unauthorized, status_count stays 0.
    {
        AuthEnvelope bad_hmac = valid_env;
        bad_hmac.hmac[0] = (bad_hmac.hmac[0] == 'a') ? 'b' : 'a';
        const std::string wire = encode_auth_envelope(bad_hmac) + "\n";
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        CHECK(send_raw(fd, wire.data(), wire.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 2000, resp));
        ::close(fd);
        DecodedMessage dec;
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::Error);
        CHECK(dec.error_reply.code == StatusCode::Unauthorized);
        CHECK_EQ(status_count.load(), 0);
    }

    // 4b. Flip 1 char in bind_id on ControllerUnbind (keeping original hmac) -> Unauthorized.
    {
        AuthEnvelope unb = valid_env;
        unb.type = MessageType::ControllerUnbind;
        unb.bind_id = 42u;
        CHECK(sign_envelope(crypto, paired->shared_secret_hex, unb));
        unb.bind_id = 43u;  // tamper payload after signing
        const std::string wire = encode_auth_envelope(unb) + "\n";
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        CHECK(send_raw(fd, wire.data(), wire.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 2000, resp));
        ::close(fd);
        DecodedMessage dec;
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::Error);
        CHECK(dec.error_reply.code == StatusCode::Unauthorized);
        CHECK_EQ(status_count.load(), 0);
    }

    // 4c. Legacy LAN Cast-to-TV commands (cast_prepare, cast_launch, cast_stop) from older clients
    //     return StatusCode::Unsupported cleanly without crashing or advancing replay state.
    for (const char *legacy_type : {"cast_prepare", "cast_launch", "cast_stop"}) {
        const std::string wire =
            std::string("{\"v\":1,\"type\":\"") + legacy_type +
            "\",\"device_id\":\"" + peers[0].device_id +
            "\",\"ts\":1798573260,\"seq\":1,\"nonce\":\"0102030405060708090a0b0c0d0e0f10\","
            "\"payload\":{\"source\":\"cloud\",\"target_id\":\"9NBLGGH4QGHW\"},"
            "\"hmac\":\"" + std::string(64, 'a') + "\"}\n";
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        CHECK(send_raw(fd, wire.data(), wire.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 2000, resp));
        ::close(fd);
        DecodedMessage dec;
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::Error);
        CHECK(dec.error_reply.code == StatusCode::Unsupported);
    }

    // 5a. Send valid raw Status -> StatusReply, status_count == 1.
    {
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        CHECK(send_raw(fd, valid_wire.data(), valid_wire.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 2000, resp));
        ::close(fd);
        DecodedMessage dec;
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::StatusReply);
        CHECK(dec.status_reply.signed_in);
        CHECK_EQ(status_count.load(), 1);
    }

    // 5b. Replay EXACT same raw wire bytes on fresh TCP connection -> ReplayRejected, count stays 1!
    {
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        CHECK(send_raw(fd, valid_wire.data(), valid_wire.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 2000, resp));
        ::close(fd);
        DecodedMessage dec;
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::Error);
        CHECK(dec.error_reply.code == StatusCode::ReplayRejected);
        CHECK_EQ(status_count.load(), 1);
    }

    // 5c. Reboot persistence: restart receiver from conf/companion.json -> replaying seq=1 is STILL
    //     rejected across restarts, while seq=2 succeeds!
    rx.stop();
    {
        PosixCompanionService rx2(rx_fs, clk);
        CHECK(rx2.start_receiver(loopback_config(), default_ready_handler(&status_count)));
        MainPump pump2(rx2);
        CHECK_EQ(rx2.paired_peers().size(), size_t{1});
        CHECK_EQ(rx2.paired_peers()[0].last_seq, uint64_t{1});

        int fd = connect_loopback(rx2.bound_tcp_port());
        CHECK(fd >= 0);
        CHECK(send_raw(fd, valid_wire.data(), valid_wire.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 2000, resp));
        ::close(fd);
        DecodedMessage dec;
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::Error);
        CHECK(dec.error_reply.code == StatusCode::ReplayRejected);
        CHECK_EQ(status_count.load(), 1);

        // Fresh seq=2 succeeds after restart.
        AuthEnvelope seq2 = valid_env;
        seq2.seq = 2;
        seq2.nonce = "1112131415161718191a1b1c1d1e1f20";
        CHECK(sign_envelope(crypto, paired->shared_secret_hex, seq2));
        const std::string wire2 = encode_auth_envelope(seq2) + "\n";
        int fd2 = connect_loopback(rx2.bound_tcp_port());
        CHECK(fd2 >= 0);
        CHECK(send_raw(fd2, wire2.data(), wire2.size()));
        CHECK(recv_line_timeout(fd2, 2000, resp));
        ::close(fd2);
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::StatusReply);
        CHECK(dec.status_reply.signed_in);
        CHECK_EQ(status_count.load(), 2);

        // Reserved v2 command with valid HMAC returns Unsupported over real TCP.
        AuthEnvelope v2 = valid_env;
        v2.type = MessageType::CouchJoin;
        v2.seq = 3;
        v2.nonce = "2122232425262728292a2b2c2d2e2f30";
        CHECK(sign_envelope(crypto, paired->shared_secret_hex, v2));
        const std::string wire_v2 = encode_auth_envelope(v2) + "\n";
        int fd3 = connect_loopback(rx2.bound_tcp_port());
        CHECK(fd3 >= 0);
        CHECK(send_raw(fd3, wire_v2.data(), wire_v2.size()));
        CHECK(recv_line_timeout(fd3, 2000, resp));
        ::close(fd3);
        CHECK(decode_tcp_message(resp, dec));
        CHECK(dec.type == MessageType::Error);
        CHECK(dec.error_reply.code == StatusCode::Unsupported);

        rx2.stop();
    }
}

// 6. Oversized (5000 B without newline), embedded NUL & malformed JSON DoS E2E.
static void test_e2e_dos_malformed_frames() {
    TempDir rx_dir("dos-rx"), tx_dir("dos-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(50000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(loopback_config(), default_ready_handler()));
    MainPump pump(rx);

    const auto info = rx.open_pairing();
    auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info.pin, info.fingerprint);
    CHECK(paired.ok());

    // 5,000-byte payload without newline -> rejected & closed immediately.
    {
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        std::string huge(5000, 'A');
        (void)send_raw(fd, huge.data(), huge.size());
        std::string resp;
        CHECK(recv_line_timeout(fd, 1000, resp));
        CHECK(resp.find("\"code\":\"invalid_message\"") != std::string::npos);
        char extra = 0;
        pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, 500) > 0) {
            CHECK(::recv(fd, &extra, 1, 0) <= 0);
        }
        ::close(fd);
    }

    // Embedded NUL payload -> rejected & closed.
    {
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        std::string nul_frame("{\"v\":1}", 7);
        nul_frame.push_back('\0');
        nul_frame += "{\"v\":1}\n";
        (void)send_raw(fd, nul_frame.data(), nul_frame.size());
        std::string resp;
        CHECK(recv_line_timeout(fd, 1000, resp));
        CHECK(resp.find("\"code\":\"invalid_message\"") != std::string::npos);
        ::close(fd);
    }

    // Invalid JSON -> rejected cleanly.
    {
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        const std::string bad = "{not valid json\n";
        CHECK(send_raw(fd, bad.data(), bad.size()));
        std::string resp;
        CHECK(recv_line_timeout(fd, 1000, resp));
        CHECK(resp.find("\"code\":\"invalid_message\"") != std::string::npos);
        ::close(fd);
    }

    // Receiver MUST remain alive and immediately serve a legitimate paired client.
    auto status = tx.query_status(info.tv_id);
    CHECK(status.ok());

    // Pipelined unauthorized burst without reading + oversized payload with SHUT_WR & tiny
    // SO_RCVBUF: verifies prompt disconnect, backpressure, zero OOM and zero CPU busy-spin.
    {
        auto cfg_bp = loopback_config();
        cfg_bp.client_idle_timeout_ms = 300;
        PosixCompanionService rx_bp(rx_fs, clk);
        CHECK(rx_bp.start_receiver(cfg_bp, default_ready_handler()));
        MainPump pump_bp(rx_bp);

        // (a) Unauthenticated client pipelines 64 unauthorized status frames without reading:
        //     server sends one error reply and closes cleanly without growing outbuf.
        int pipe_fd = connect_loopback(rx_bp.bound_tcp_port());
        CHECK(pipe_fd >= 0);
        int tiny_buf = 4096;
        ::setsockopt(pipe_fd, SOL_SOCKET, SO_RCVBUF, &tiny_buf, sizeof(tiny_buf));
        std::string burst;
        const std::string unauth_line =
            std::string("{\"v\":1,\"type\":\"status\",\"device_id\":\"deadbeef01234567\",\"ts\":") +
            "1798573260,\"seq\":1,\"nonce\":\"0102030405060708090a0b0c0d0e0f10\",\"payload\":{},"
            "\"hmac\":\"" +
            std::string(64, 'a') + "\"}\n";
        for (int i = 0; i < 64; ++i) burst += unauth_line;
        (void)send_raw(pipe_fd, burst.data(), burst.size());
        ::shutdown(pipe_fd, SHUT_WR);
        std::string first_reply;
        CHECK(recv_line_timeout(pipe_fd, 1000, first_reply));
        CHECK(first_reply.find("\"code\":\"unauthorized\"") != std::string::npos);
        // Server must close promptly (no 64 queued replies, no hang).
        char eof_buf[256];
        pollfd epfd{pipe_fd, POLLIN, 0};
        if (::poll(&epfd, 1, 500) > 0) {
            CHECK(::recv(pipe_fd, eof_buf, sizeof(eof_buf), 0) <= 0);
        }
        ::close(pipe_fd);

        // (b) Oversized write + SHUT_WR without reading: verify zero 100% CPU busy-spin!
        int spin_fd = connect_loopback(rx_bp.bound_tcp_port());
        CHECK(spin_fd >= 0);
        ::setsockopt(spin_fd, SOL_SOCKET, SO_RCVBUF, &tiny_buf, sizeof(tiny_buf));
        std::string oversize(8192, 'X');
        (void)send_raw(spin_fd, oversize.data(), oversize.size());
        ::shutdown(spin_fd, SHUT_WR);

        timespec cpu0{}, cpu1{};
        ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu0);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu1);
        const int64_t cpu_ms =
            (static_cast<int64_t>(cpu1.tv_sec - cpu0.tv_sec) * 1000) +
            (static_cast<int64_t>(cpu1.tv_nsec - cpu0.tv_nsec) / 1000000);
        // Busy-spin would consume ~150 ms of process CPU time; clean poll() stays tiny.
        CHECK(cpu_ms < 80);
        ::close(spin_fd);

        // Legitimate client remains responsive right after DoS attempts.
        const auto bp_info = rx_bp.open_pairing();
        auto bp_pair =
            tx.pair_with_tv("127.0.0.1", rx_bp.bound_tcp_port(), bp_info.pin, bp_info.fingerprint);
        CHECK(bp_pair.ok());
        auto bp_status = tx.query_status(bp_info.tv_id);
        CHECK(bp_status.ok());

        // (c) Paired client pipelines many valid Status commands without reading:
        //     backpressure bounds server outbuf, keeps Client B responsive, and avoids CPU spin.
        const auto bp_peers = rx_bp.paired_peers();
        CHECK(!bp_peers.empty());
        if (!bp_peers.empty() && bp_pair.ok()) {
            const CryptoOps crypto = openssl_crypto_ops();
            int valid_pipe_fd = connect_loopback(rx_bp.bound_tcp_port());
            CHECK(valid_pipe_fd >= 0);
            ::setsockopt(valid_pipe_fd, SOL_SOCKET, SO_RCVBUF, &tiny_buf, sizeof(tiny_buf));
            std::string valid_burst;
            for (uint64_t seq = 10; seq < 90; ++seq) {
                AuthEnvelope env;
                env.version = kProtocolVersion;
                env.type = MessageType::Status;
                env.device_id = bp_peers[0].device_id;
                env.ts = 1798573260;
                env.seq = seq;
                char nbuf[33];
                snprintf(nbuf, sizeof(nbuf), "aa%030llx", static_cast<unsigned long long>(seq));
                env.nonce = nbuf;
                CHECK(sign_envelope(crypto, bp_pair->shared_secret_hex, env));
                valid_burst += encode_auth_envelope(env) + "\n";
            }
            (void)send_raw(valid_pipe_fd, valid_burst.data(), valid_burst.size());
            // Do not read responses; verify server still serves another request promptly and closes
            // or bounds the stalled pipeliner cleanly without spinning CPU.
            timespec c0{}, c1{};
            ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
            const int64_t bp_cpu_ms =
                (static_cast<int64_t>(c1.tv_sec - c0.tv_sec) * 1000) +
                (static_cast<int64_t>(c1.tv_nsec - c0.tv_nsec) / 1000000);
            CHECK(bp_cpu_ms < 120);
            ::close(valid_pipe_fd);
        }

        rx_bp.stop();
    }

    rx.stop();
}

// Malicious remote server returning retry_after_s = INT_MAX must NOT trigger signed overflow UB.
static void test_e2e_remote_retry_after_overflow_clamped() {
    TempDir tx_dir("retry-tx");
    storage::FileStorage tx_fs(tx_dir.path);
    MockClock clk(95000, 1798573260);

    // Start a tiny raw TCP responder on 127.0.0.1:0 returning retry_after_s = 2147483647.
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(lfd >= 0);
    int yes = 1;
    ::setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port = htons(0);
    ::inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
    CHECK_EQ(::bind(lfd, reinterpret_cast<sockaddr *>(&sin), sizeof(sin)), 0);
    CHECK_EQ(::listen(lfd, 2), 0);
    socklen_t slen = sizeof(sin);
    CHECK_EQ(::getsockname(lfd, reinterpret_cast<sockaddr *>(&sin), &slen), 0);
    const uint16_t fake_port = ntohs(sin.sin_port);
    CHECK(fake_port != 0);

    std::thread server([lfd]() {
        int cfd = ::accept(lfd, nullptr, nullptr);
        if (cfd >= 0) {
            std::string req;
            (void)recv_line_timeout(cfd, 1000, req);
            const std::string reply =
                "{\"v\":1,\"type\":\"error\",\"code\":\"locked_out\",\"detail\":\"rate\","
                "\"retry_after_s\":2147483647}\n";
            (void)send_raw(cfd, reply.data(), reply.size());
            ::close(cfd);
        }
        ::close(lfd);
    });

    PosixCompanionService tx(tx_fs, clk);
    auto res = tx.request_pair_approval("127.0.0.1", fake_port, "Phone", {}, 2000);
    server.join();
    CHECK(!res.ok());
    CHECK_EQ(res.error().code, std::string("locked_out"));
    CHECK_EQ(res.error().message_key, std::string("companion.locked_out:3600"));
}

// 7. Slowloris concurrent client resilience & idle timeout E2E.
static void test_e2e_slowloris_resilience() {
    TempDir rx_dir("slow-rx"), tx_dir("slow-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(60000, 1798573260);

    auto cfg = loopback_config();
    cfg.client_idle_timeout_ms = 350;  // fast deterministic timeout for E2E

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(cfg, default_ready_handler()));
    MainPump pump(rx);

    const auto info = rx.open_pairing();
    auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info.pin, info.fingerprint);
    CHECK(paired.ok());

    // Client A connects, sends 10 partial bytes and stalls.
    int slow_fd = connect_loopback(rx.bound_tcp_port());
    CHECK(slow_fd >= 0);
    const char partial[10] = {'{', '"', 'v', '"', ':', '1', ',', '"', 't', 'y'};
    CHECK(send_raw(slow_fd, partial, sizeof(partial)));

    // Client B concurrently gets an immediate response while Client A is stalled.
    auto t0 = std::chrono::steady_clock::now();
    auto status = tx.query_status(info.tv_id);
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    CHECK(status.ok());
    CHECK(elapsed_ms < 250);

    // Wait for Client A to be closed by the receiver's idle timeout.
    pollfd pfd{slow_fd, POLLIN, 0};
    int pr = ::poll(&pfd, 1, 1500);
    CHECK(pr > 0);
    char buf[16];
    ssize_t n = ::recv(slow_fd, buf, sizeof(buf), 0);
    CHECK(n <= 0);
    ::close(slow_fd);

    // Concurrent client cap (kMaxConcurrentClients = 4): 5th client gets Busy immediately.
    std::vector<int> held;
    for (size_t i = 0; i < kMaxConcurrentClients; ++i) {
        int fd = connect_loopback(rx.bound_tcp_port());
        CHECK(fd >= 0);
        if (fd >= 0) held.push_back(fd);
    }
    // Give poll() a moment to accept all 4 held sockets.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    int fifth = connect_loopback(rx.bound_tcp_port());
    CHECK(fifth >= 0);
    if (fifth >= 0) {
        std::string busy_resp;
        CHECK(recv_line_timeout(fifth, 1000, busy_resp));
        CHECK(busy_resp.find("\"code\":\"busy\"") != std::string::npos);
        ::close(fifth);
    }
    for (int fd : held) ::close(fd);
    rx.stop();
}

// 8. Background Pause/Resume, /proc/self/fd leak check & < 100 ms stop E2E.
static void test_e2e_pause_resume_and_fd_hygiene() {
    TempDir rx_dir("pause-rx"), tx_dir("pause-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(80000, 1798573260);

    const int baseline_fds = count_open_fds();
    CHECK(baseline_fds > 0);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(loopback_config(), default_ready_handler()));
    const uint16_t tcp_port = rx.bound_tcp_port();
    CHECK(tcp_port != 0);

    // Active: TCP connect succeeds.
    {
        int fd = connect_loopback(tcp_port);
        CHECK(fd >= 0);
        if (fd >= 0) ::close(fd);
    }

    // Paused: listening socket closed immediately -> connect refused and bound ports are 0!
    rx.set_paused(true);
    CHECK(rx.paused());
    CHECK_EQ(rx.bound_tcp_port(), uint16_t{0});
    CHECK_EQ(rx.bound_udp_port(), uint16_t{0});
    {
        int fd = connect_loopback(tcp_port);
        CHECK(fd < 0);
        if (fd >= 0) ::close(fd);
    }

    // Resumed: listening socket reopened -> reachable again!
    rx.set_paused(false);
    CHECK(!rx.paused());
    const uint16_t resumed_port = rx.bound_tcp_port();
    CHECK(resumed_port != 0);
    {
        int fd = connect_loopback(resumed_port);
        CHECK(fd >= 0);
        if (fd >= 0) ::close(fd);
    }

    // Stop completes in < 100 ms and returns /proc/self/fd count to exact baseline!
    auto t0 = std::chrono::steady_clock::now();
    rx.stop();
    auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
    CHECK(!rx.running());
    CHECK(stop_ms < 100);

    const int after_fds = count_open_fds();
    CHECK_EQ(after_fds, baseline_fds);
}

// 9. Unpair / Sign-Out Wipe E2E: deletes conf/companion.json & rejects subsequent HMAC commands.
static void test_e2e_wipe_immediate_rejection() {
    TempDir rx_dir("wipe-rx"), tx_dir("wipe-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(90000, 1798573260);
    std::atomic<int> status_count{0};

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);
    CHECK(rx.start_receiver(loopback_config(), default_ready_handler(&status_count)));
    MainPump pump(rx);

    const auto info = rx.open_pairing();
    auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info.pin, info.fingerprint);
    CHECK(paired.ok());

    const std::string store_file = rx_dir.path + "/companion.json";
    CHECK_EQ(::access(store_file.c_str(), F_OK), 0);

    // Valid command succeeds before wipe.
    auto ok_reply = tx.query_status(info.tv_id);
    CHECK(ok_reply.ok());
    CHECK(ok_reply->signed_in);
    CHECK_EQ(status_count.load(), 1);

    // Wipe deletes conf/companion.json and immediately invalidates previously paired client!
    rx.wipe_all();
    CHECK(::access(store_file.c_str(), F_OK) != 0);
    CHECK(rx.paired_peers().empty());

    auto rejected = tx.query_status(info.tv_id);
    CHECK(!rejected.ok());
    CHECK_EQ(rejected.error().code, std::string("unauthorized"));
    CHECK_EQ(status_count.load(), 1);

    // Re-pair (wipe_all rotated tv_id), test controller bind/unbind and authenticated send_unpair RPC end-to-end.
    const auto info2 = rx.open_pairing();
    CHECK(info2.tv_id != info.tv_id);
    CHECK(tx.forget_tv(info.tv_id));
    auto paired2 = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), info2.pin, info2.fingerprint);
    CHECK(paired2.ok());
    auto bind_res = tx.bind_controller(info2.tv_id);
    CHECK(bind_res.ok());
    auto unbind_res = tx.unbind_controller(info2.tv_id, bind_res->bind_id);
    CHECK(unbind_res.ok());
    auto unpair_res = tx.send_unpair(info2.tv_id);
    CHECK(unpair_res.ok());
    CHECK(rx.paired_peers().empty());
    CHECK(tx.paired_tvs().empty());

    // Calling set_paused(true) while a MainTask is waiting (UI pump stopped) must NOT stall 1500 ms.
    rx.stop();
    {
        PosixCompanionService rx_stall(rx_fs, clk);
        std::atomic<int> wake_count{0};
        rx_stall.set_wake_callback([&] { wake_count.fetch_add(1, std::memory_order_relaxed); });
        CHECK(rx_stall.start_receiver(loopback_config(), default_ready_handler()));
        const auto pinfo = rx_stall.open_pairing();
        auto p = tx.pair_with_tv("127.0.0.1", rx_stall.bound_tcp_port(), pinfo.pin, pinfo.fingerprint);
        CHECK(p.ok());
        // Intentionally do NOT pump poll_main(): issue a Status call on a background thread.
        std::thread caller([&] { (void)tx.query_status(pinfo.tv_id, 2000); });
        // Wait briefly until wake_callback fires (meaning MainTask is queued & worker is waiting).
        auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (wake_count.load(std::memory_order_acquire) < 2 &&
               std::chrono::steady_clock::now() < wait_deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        auto t0 = std::chrono::steady_clock::now();
        rx_stall.set_paused(true);
        auto pause_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        CHECK(pause_ms < 200);
        caller.join();
        rx_stall.set_wake_callback({});
        rx_stall.stop();
    }
}

// 11. DHCP IP/port refresh on discovery: when a paired TV restarts on a new TCP port,
//     discover_tvs() automatically refreshes saved PairedTv endpoint and persists it.
static void test_e2e_discovery_refreshes_paired_tv_endpoint() {
    TempDir rx_dir("dhcp-rx"), tx_dir("dhcp-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(120000, 1798573260);

    PosixCompanionService tx(tx_fs, clk);
    std::string tv_id;
    uint16_t old_tcp_port = 0;
    {
        PosixCompanionService rx1(rx_fs, clk);
        CHECK(rx1.start_receiver(loopback_config(), default_ready_handler()));
        MainPump pump1(rx1);
        const auto info = rx1.open_pairing();
        tv_id = info.tv_id;
        old_tcp_port = rx1.bound_tcp_port();
        auto paired = tx.pair_with_tv("127.0.0.1", old_tcp_port, info.pin, info.fingerprint);
        CHECK(paired.ok());
        CHECK(tx.query_status(tv_id).ok());
        rx1.stop();
    }

    // Hold old_tcp_port briefly so rx2 is guaranteed to bind a DIFFERENT ephemeral TCP port.
    int hold_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(hold_fd >= 0);
    sockaddr_in haddr{};
    haddr.sin_family = AF_INET;
    haddr.sin_port = htons(old_tcp_port);
    ::inet_pton(AF_INET, "127.0.0.1", &haddr.sin_addr);
    const bool held = ::bind(hold_fd, reinterpret_cast<sockaddr *>(&haddr), sizeof(haddr)) == 0;

    PosixCompanionService rx2(rx_fs, clk);
    CHECK(rx2.start_receiver(loopback_config(), default_ready_handler()));
    MainPump pump2(rx2);
    const uint16_t new_tcp_port = rx2.bound_tcp_port();
    if (held) CHECK(new_tcp_port != old_tcp_port);
    ::close(hold_fd);

    // Discovery sees the same paired tv_id at the new port and refreshes tx's saved PairedTv!
    const auto found = tx.discover_tvs(500, "127.0.0.1", rx2.bound_udp_port());
    CHECK_EQ(found.size(), size_t{1});
    const auto saved = tx.paired_tvs();
    CHECK_EQ(saved.size(), size_t{1});
    if (!saved.empty()) {
        CHECK_EQ(saved[0].tv_id, tv_id);
        CHECK_EQ(saved[0].last_host, std::string("127.0.0.1"));
        CHECK_EQ(saved[0].tcp_port, new_tcp_port);
    }

    // Reloading from disk also sees the persisted refreshed port, and authenticated RPC succeeds.
    PosixCompanionService tx_reloaded(tx_fs, clk);
    const auto reloaded = tx_reloaded.paired_tvs();
    CHECK_EQ(reloaded.size(), size_t{1});
    if (!reloaded.empty()) CHECK_EQ(reloaded[0].tcp_port, new_tcp_port);
    CHECK(tx_reloaded.query_status(tv_id).ok());
    rx2.stop();
}

// 12. Cancellable outbound RPCs: cancelling an active discover_tvs(1500) or silent TCP pairing
//     call aborts promptly (< 200 ms) so shutdown never triggers Android ANR and user actions
//     can supersede an active auto-scan immediately.
static void test_e2e_outbound_rpc_cancellation() {
    TempDir tx_dir("cancel-tx");
    storage::FileStorage tx_fs(tx_dir.path);
    MockClock clk(130000, 1798573260);
    PosixCompanionService tx(tx_fs, clk);

    // (a) Cancel a 1500 ms UDP discovery after 35 ms -> must return promptly (< 200 ms).
    {
        std::atomic<bool> cancel{false};
        std::thread trigger([&cancel] {
            std::this_thread::sleep_for(std::chrono::milliseconds(35));
            cancel.store(true, std::memory_order_release);
        });
        const auto t0 = std::chrono::steady_clock::now();
        const auto found = tx.discover_tvs(1500, "127.0.0.1", 1, [&cancel] {
            return cancel.load(std::memory_order_acquire);
        });
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
        trigger.join();
        CHECK(found.empty());
        CHECK(elapsed_ms < 200);
    }

    // (b) Cancel a 4000 ms TCP pair_with_tv() stalled waiting for a server reply -> must abort
    //     promptly (< 200 ms) with error code "cancelled".
    {
        int srv = ::socket(AF_INET, SOCK_STREAM, 0);
        CHECK(srv >= 0);
        int yes = 1;
        ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(0);
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        CHECK_EQ(::bind(srv, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);
        CHECK_EQ(::listen(srv, 2), 0);
        socklen_t alen = sizeof(addr);
        CHECK_EQ(::getsockname(srv, reinterpret_cast<sockaddr *>(&addr), &alen), 0);
        const uint16_t stall_port = ntohs(addr.sin_port);

        std::atomic<bool> stop_srv{false};
        std::thread acceptor([&] {
            pollfd pfd{srv, POLLIN, 0};
            if (::poll(&pfd, 1, 1000) > 0) {
                int cfd = ::accept(srv, nullptr, nullptr);
                if (cfd >= 0) {
                    while (!stop_srv.load(std::memory_order_acquire)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                    ::close(cfd);
                }
            }
        });

        std::atomic<bool> cancel{false};
        std::thread trigger([&cancel] {
            std::this_thread::sleep_for(std::chrono::milliseconds(35));
            cancel.store(true, std::memory_order_release);
        });
        const auto t0 = std::chrono::steady_clock::now();
        auto res = tx.pair_with_tv("127.0.0.1", stall_port, "123456", {}, "Phone", 4000,
                                   [&cancel] { return cancel.load(std::memory_order_acquire); });
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
        trigger.join();
        stop_srv.store(true, std::memory_order_release);
        acceptor.join();
        ::close(srv);

        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("cancelled"));
        CHECK(elapsed_ms < 200);
    }
}

// 12. Full loopback E2E: Phone pair_request -> TV pending (matching 4-digit code) -> TV Allow ->
//     Phone pair_status approved + HMAC proof verified -> Phone immediately sends signed ControllerBind!
static void test_e2e_approval_full_flow_and_controller_bind() {
    TempDir rx_dir("appr-rx"), tx_dir("appr-tx");
    storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
    MockClock clk(100000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx(tx_fs, clk);

    std::mutex prompt_mu;
    ApprovalPromptInfo tv_prompt;
    std::atomic<bool> prompt_received{false};

    auto h = default_ready_handler();
    h.on_incoming_pair_request = [&](const ApprovalPromptInfo &info) {
        std::lock_guard<std::mutex> lock(prompt_mu);
        tv_prompt = info;
        prompt_received.store(true, std::memory_order_release);
    };
    CHECK(rx.start_receiver(loopback_config("Living Room TV"), std::move(h)));
    MainPump pump(rx);

    std::mutex phone_mu;
    ApprovalPendingInfo phone_pending;
    std::atomic<bool> phone_saw_pending{false};

    std::optional<Result<PairedTv>> pair_result;
    std::thread phone_thread([&] {
        pair_result = tx.request_pair_approval(
            "127.0.0.1", rx.bound_tcp_port(), "Pixel 9",
            [&](const ApprovalPendingInfo &info) {
                std::lock_guard<std::mutex> lock(phone_mu);
                phone_pending = info;
                phone_saw_pending.store(true, std::memory_order_release);
            },
            10000);
    });

    // Wait for both sides to enter pending with matching 4-digit visual codes.
    for (int i = 0; i < 200 && !(prompt_received.load(std::memory_order_acquire) &&
                                 phone_saw_pending.load(std::memory_order_acquire));
         ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(prompt_received.load(std::memory_order_acquire));
    CHECK(phone_saw_pending.load(std::memory_order_acquire));

    std::string req_id;
    std::string tv_code;
    {
        std::lock_guard<std::mutex> lock(prompt_mu);
        req_id = tv_prompt.request_id;
        tv_code = tv_prompt.match_code;
        CHECK_EQ(tv_prompt.device_name, std::string("Pixel 9"));
        CHECK(is_valid_match_code(tv_code));
    }
    {
        std::lock_guard<std::mutex> lock(phone_mu);
        CHECK_EQ(phone_pending.match_code, tv_code);
        CHECK_EQ(phone_pending.request_id, req_id);
    }
    CHECK(rx.paired_peers().empty());

    // Explicit TV Allow completes pairing.
    CHECK(rx.approve_pair_request(req_id));
    phone_thread.join();

    CHECK(pair_result.has_value());
    CHECK(pair_result->ok());
    CHECK_EQ(rx.paired_peers().size(), size_t{1});
    CHECK_EQ(tx.paired_tvs().size(), size_t{1});

    // Phone immediately sends signed ControllerBind -> TV accepts!
    auto bind_res = tx.bind_controller((*pair_result)->tv_id, 3000);
    CHECK(bind_res.ok());
    CHECK(bind_res->bind_id != 0u);
    CHECK(tx.unbind_controller((*pair_result)->tv_id, bind_res->bind_id, 3000).ok());

    rx.stop();
}

// 14. Security & anti-spam E2E: tv_busy while streaming, pair_busy on concurrent 2nd peer,
//     Decline -> 30s cooldown, 30s TTL expiry auto-decline, Phone pair_cancel dismisses TV prompt,
//     and sign-out wipe cancels active prompt & revokes peers.
static void test_e2e_approval_security_antispam_and_cancel() {
    TempDir rx_dir("appr-sec-rx"), tx1_dir("appr-sec-tx1"), tx2_dir("appr-sec-tx2");
    storage::FileStorage rx_fs(rx_dir.path), tx1_fs(tx1_dir.path), tx2_fs(tx2_dir.path);
    MockClock clk(200000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx1(tx1_fs, clk);
    PosixCompanionService tx2(tx2_fs, clk);

    std::atomic<bool> tv_streaming{true};
    std::atomic<int> incoming_count{0};
    std::atomic<int> closed_count{0};
    std::mutex prompt_mu;
    std::string last_req_id;

    auto h = default_ready_handler();
    h.check_approval_eligible = [&]() {
        ApprovalEligibility elig;
        elig.receiver_enabled = true;
        elig.signed_in = true;
        elig.tv_busy = tv_streaming.load(std::memory_order_acquire);
        return elig;
    };
    h.on_incoming_pair_request = [&](const ApprovalPromptInfo &info) {
        {
            std::lock_guard<std::mutex> lock(prompt_mu);
            last_req_id = info.request_id;
        }
        incoming_count.fetch_add(1, std::memory_order_release);
    };
    h.on_pair_request_closed = [&](const std::string &) {
        closed_count.fetch_add(1, std::memory_order_release);
    };
    CHECK(rx.start_receiver(loopback_config("Living Room TV"), std::move(h)));
    MainPump pump(rx);

    // (a) Actively streaming TV rejects with tv_busy and never pops up prompt.
    {
        auto res = tx1.request_pair_approval("127.0.0.1", rx.bound_tcp_port(), "Phone 1", {}, 3000);
        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("tv_busy"));
        CHECK_EQ(incoming_count.load(std::memory_order_acquire), 0);
    }

    tv_streaming.store(false, std::memory_order_release);

    // (b) Concurrent 2nd peer gets pair_busy; Decline triggers 30s cooldown.
    {
        std::atomic<bool> p1_pending{false};
        std::optional<Result<PairedTv>> p1_res;
        std::thread t1([&] {
            p1_res = tx1.request_pair_approval(
                "127.0.0.1", rx.bound_tcp_port(), "Phone 1",
                [&](const ApprovalPendingInfo &) {
                    p1_pending.store(true, std::memory_order_release);
                },
                10000);
        });
        for (int i = 0; i < 200 && !p1_pending.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(p1_pending.load(std::memory_order_acquire));

        auto p2_busy =
            tx2.request_pair_approval("127.0.0.1", rx.bound_tcp_port(), "Phone 2", {}, 3000);
        CHECK(!p2_busy.ok());
        CHECK_EQ(p2_busy.error().code, std::string("pair_busy"));

        std::string req_id;
        {
            std::lock_guard<std::mutex> lock(prompt_mu);
            req_id = last_req_id;
        }
        CHECK(rx.decline_pair_request(req_id));
        t1.join();
        CHECK(p1_res.has_value());
        CHECK(!p1_res->ok());
        CHECK_EQ(p1_res->error().code, std::string("declined"));

        // Immediate retry blocked by 30s cooldown (both peer_id and 127.0.0.1 IP!), with retry_after_s propagated!
        auto p1_cd =
            tx1.request_pair_approval("127.0.0.1", rx.bound_tcp_port(), "Phone 1", {}, 3000);
        CHECK(!p1_cd.ok());
        CHECK_EQ(p1_cd.error().code, std::string("cooldown"));
        CHECK(p1_cd.error().message_key.find("companion.cooldown:") == 0);

        clk.advance_ms(kApprovalCooldownMs + 500);
    }

    // (c) 30s TTL expiry auto-declines, fires on_pair_request_closed, and arms cooldown.
    {
        const int closed_before = closed_count.load(std::memory_order_acquire);
        std::atomic<bool> p1_pending{false};
        std::optional<Result<PairedTv>> p1_res;
        std::thread t1([&] {
            p1_res = tx1.request_pair_approval(
                "127.0.0.1", rx.bound_tcp_port(), "Phone 1",
                [&](const ApprovalPendingInfo &) {
                    p1_pending.store(true, std::memory_order_release);
                },
                10000);
        });
        for (int i = 0; i < 200 && !p1_pending.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(p1_pending.load(std::memory_order_acquire));

        clk.advance_ms(kApprovalPromptTtlMs + 100);
        t1.join();
        CHECK(p1_res.has_value());
        CHECK(!p1_res->ok());
        CHECK_EQ(p1_res->error().code, std::string("expired"));
        for (int i = 0; i < 100 && closed_count.load(std::memory_order_acquire) == closed_before;
             ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(closed_count.load(std::memory_order_acquire) > closed_before);
        CHECK(!rx.pending_approval_info().active);

        clk.advance_ms(kApprovalCooldownMs + 500);
    }

    // (d) Phone pair_cancel dismisses TV prompt immediately.
    {
        const int closed_before = closed_count.load(std::memory_order_acquire);
        std::atomic<bool> p1_pending{false};
        std::atomic<bool> cancel{false};
        std::optional<Result<PairedTv>> p1_res;
        std::thread t1([&] {
            p1_res = tx1.request_pair_approval(
                "127.0.0.1", rx.bound_tcp_port(), "Phone 1",
                [&](const ApprovalPendingInfo &) {
                    p1_pending.store(true, std::memory_order_release);
                },
                10000, [&cancel] { return cancel.load(std::memory_order_acquire); });
        });
        for (int i = 0; i < 200 && !p1_pending.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(p1_pending.load(std::memory_order_acquire));
        CHECK(rx.pending_approval_info().active);

        cancel.store(true, std::memory_order_release);
        t1.join();
        CHECK(p1_res.has_value());
        CHECK(!p1_res->ok());
        CHECK_EQ(p1_res->error().code, std::string("cancelled"));
        for (int i = 0; i < 100 && closed_count.load(std::memory_order_acquire) == closed_before;
             ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(closed_count.load(std::memory_order_acquire) > closed_before);
        CHECK(!rx.pending_approval_info().active);
    }

    // (e) Sign-out wipe cancels an active approval prompt immediately.
    {
        std::atomic<bool> p1_pending{false};
        std::optional<Result<PairedTv>> p1_res;
        std::thread t1([&] {
            p1_res = tx1.request_pair_approval(
                "127.0.0.1", rx.bound_tcp_port(), "Phone 1",
                [&](const ApprovalPendingInfo &) {
                    p1_pending.store(true, std::memory_order_release);
                },
                10000);
        });
        for (int i = 0; i < 200 && !p1_pending.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(p1_pending.load(std::memory_order_acquire));
        CHECK(rx.pending_approval_info().active);
        rx.wipe_all();
        CHECK(!rx.pending_approval_info().active);
        t1.join();
        CHECK(p1_res.has_value());
        CHECK(!p1_res->ok());
    }

    rx.stop();
}

// 15. Fast shutdown cancellation of request_pair_approval() against a stalled/unresponsive peer
//     MUST complete in <= 50 ms (never blocking 500 ms inside send_best_effort_cancel), AND
//     wipe_all() right after approve_pair_request() must not rewrite companion.json.
static void test_e2e_approval_fast_shutdown_and_wipe_persist() {
    // (a) Stalled TCP peer after Pending: fast_shutdown aborts in <= 50 ms!
    {
        TempDir tx_dir("appr-shut-tx");
        storage::FileStorage tx_fs(tx_dir.path);
        MockClock clk(300000, 1798573260);
        PosixCompanionService tx(tx_fs, clk);
        const CryptoOps crypto = openssl_crypto_ops();
        KeyPair fake_tv_kp{};
        CHECK(crypto.generate_x25519(fake_tv_kp));
        const std::string fake_pk_t = bytes_to_hex(fake_tv_kp.pub.data(), fake_tv_kp.pub.size());

        int srv = ::socket(AF_INET, SOCK_STREAM, 0);
        CHECK(srv >= 0);
        int yes = 1;
        ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(0);
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        CHECK_EQ(::bind(srv, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);
        CHECK_EQ(::listen(srv, 4), 0);
        socklen_t alen = sizeof(addr);
        CHECK_EQ(::getsockname(srv, reinterpret_cast<sockaddr *>(&addr), &alen), 0);
        const uint16_t stall_port = ntohs(addr.sin_port);

        std::atomic<bool> stop_srv{false};
        std::thread fake_tv([&] {
            // 1st connection: reply Pending to pair_request.
            pollfd pfd{srv, POLLIN, 0};
            if (::poll(&pfd, 1, 2000) > 0) {
                int cfd = ::accept(srv, nullptr, nullptr);
                if (cfd >= 0) {
                    std::string line;
                    if (recv_line_timeout(cfd, 1000, line)) {
                        DecodedMessage dec;
                        if (decode_tcp_message(line, dec) &&
                            dec.type == MessageType::PairApprovalRequest) {
                            PairStatusReplyMessage rep;
                            rep.status = ApprovalStatus::Pending;
                            rep.tv_id = "1122334455667788";
                            rep.label = "Stalled TV";
                            rep.pk_t = fake_pk_t;
                            rep.request_id = dec.pair_approval_request.request_id;
                            rep.expires_in_s = 30;
                            const std::string wire = encode_pair_status_reply(rep) + "\n";
                            (void)send_raw(cfd, wire.data(), wire.size());
                        }
                    }
                    ::close(cfd);
                }
            }
            // Subsequent connections (e.g. pair_status or pair_cancel): accept and stall silently!
            std::vector<int> held;
            while (!stop_srv.load(std::memory_order_acquire)) {
                pollfd spfd{srv, POLLIN, 0};
                if (::poll(&spfd, 1, 20) > 0) {
                    int cfd = ::accept(srv, nullptr, nullptr);
                    if (cfd >= 0) held.push_back(cfd);
                }
            }
            for (int fd : held) ::close(fd);
        });

        std::atomic<bool> saw_pending{false};
        std::atomic<bool> cancel{false};
        std::atomic<bool> fast_shutdown{false};
        std::chrono::steady_clock::time_point shut_t0;
        std::atomic<bool> shut_armed{false};

        std::thread trigger([&] {
            for (int i = 0; i < 200 && !saw_pending.load(std::memory_order_acquire); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            shut_t0 = std::chrono::steady_clock::now();
            shut_armed.store(true, std::memory_order_release);
            fast_shutdown.store(true, std::memory_order_release);
            cancel.store(true, std::memory_order_release);
        });

        auto res = tx.request_pair_approval(
            "127.0.0.1", stall_port, "Phone",
            [&](const ApprovalPendingInfo &) {
                saw_pending.store(true, std::memory_order_release);
            },
            10000, [&cancel] { return cancel.load(std::memory_order_acquire); },
            [&fast_shutdown] { return fast_shutdown.load(std::memory_order_acquire); });
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - shut_t0)
                                    .count();

        trigger.join();
        stop_srv.store(true, std::memory_order_release);
        fake_tv.join();
        ::close(srv);

        CHECK(saw_pending.load(std::memory_order_acquire));
        CHECK(shut_armed.load(std::memory_order_acquire));
        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("cancelled"));
        CHECK(elapsed_ms <= 50);
    }

    // (b) Immediate wipe_all() after approve_pair_request() clears persist_pending_ so
    //     companion.json stays deleted on disk.
    {
        TempDir rx_dir("appr-wipe-rx"), tx_dir("appr-wipe-tx");
        storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
        MockClock clk(400000, 1798573260);
        PosixCompanionService rx(rx_fs, clk);
        PosixCompanionService tx(tx_fs, clk);

        std::mutex pmu;
        std::string req_id;
        std::atomic<bool> got_req{false};
        auto h = default_ready_handler();
        h.on_incoming_pair_request = [&](const ApprovalPromptInfo &info) {
            std::lock_guard<std::mutex> lock(pmu);
            req_id = info.request_id;
            got_req.store(true, std::memory_order_release);
        };
        CHECK(rx.start_receiver(loopback_config("Wipe TV"), std::move(h)));
        MainPump pump(rx);

        std::atomic<bool> cancel{false};
        std::thread phone([&] {
            (void)tx.request_pair_approval(
                "127.0.0.1", rx.bound_tcp_port(), "Phone", {}, 5000,
                [&cancel] { return cancel.load(std::memory_order_acquire); },
                [&cancel] { return cancel.load(std::memory_order_acquire); });
        });
        for (int i = 0; i < 200 && !got_req.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(got_req.load(std::memory_order_acquire));
        std::string id_copy;
        {
            std::lock_guard<std::mutex> lock(pmu);
            id_copy = req_id;
        }
        CHECK(rx.approve_pair_request(id_copy));
        rx.wipe_all();
        cancel.store(true, std::memory_order_release);
        phone.join();
        rx.stop();

        struct stat st{};
        CHECK(::stat((rx_dir.path + "/companion.json").c_str(), &st) != 0);
    }
}

// 16. Wireless Phone Controller real POSIX loopback E2E:
//     pair -> TCP controller_bind -> 60 Hz UDP "OXCI" input -> tampered packet dropped
//     (replay window intact) -> second phone Busy -> 500 ms deadman neutralization ->
//     5000 ms auto-unbind -> kFlagUnbind fast disconnect & <= 50 ms sender teardown ->
//     TCP controller_unbind & pause/wipe cleanup.
static void test_e2e_wireless_controller_udp_and_deadman() {
    TempDir rx_dir("wctrl-rx"), tx1_dir("wctrl-tx1"), tx2_dir("wctrl-tx2");
    storage::FileStorage rx_fs(rx_dir.path), tx1_fs(tx1_dir.path), tx2_fs(tx2_dir.path);
    MockClock clk(500000, 1798573260);

    PosixCompanionService rx(rx_fs, clk);
    PosixCompanionService tx1(tx1_fs, clk);
    PosixCompanionService tx2(tx2_fs, clk);

    std::mutex obs_mu;
    GamepadState last_state{};
    bool last_present = false;
    std::string last_name;
    int input_events = 0;
    std::vector<bool> presence_toasts;

    rx.set_controller_input_callback(
        [&](const GamepadState &state, bool present, const std::string &name) {
            std::lock_guard<std::mutex> lock(obs_mu);
            last_state = state;
            last_present = present;
            last_name = name;
            ++input_events;
        });

    auto cfg = loopback_config("Controller TV");
    cfg.capabilities = caps::kController;
    auto h = default_ready_handler();
    h.check_controller_bind_eligible = []() { return ControllerBindEligibility{true, true, true}; };
    h.on_controller_presence_changed = [&](bool connected, const std::string &) {
        std::lock_guard<std::mutex> lock(obs_mu);
        presence_toasts.push_back(connected);
    };

    CHECK(rx.start_receiver(cfg, std::move(h)));
    MainPump pump(rx);

    // Pair tx1 and tx2.
    auto pin1 = rx.open_pairing();
    auto paired1 = tx1.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin1.pin, pin1.fingerprint,
                                    "Phone One");
    CHECK(paired1.ok());
    CHECK_EQ(paired1->caps, caps::kController);

    auto pin2 = rx.open_pairing(true);
    auto paired2 = tx2.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin2.pin, pin2.fingerprint,
                                    "Phone Two");
    CHECK(paired2.ok());

    auto wait_until = [&](auto pred, int timeout_ms = 1000) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return pred();
    };

    // TCP controller_bind from tx1 succeeds and emits connect toast + present=true.
    auto bind1 = tx1.bind_controller(paired1->tv_id);
    CHECK(bind1.ok());
    if (!bind1.ok()) {
        rx.stop();
        return;
    }
    CHECK(bind1->bind_id != 0u);
    CHECK(is_valid_nonce(bind1->bind_nonce));
    CHECK_EQ(bind1->udp_port, rx.bound_udp_port());
    CHECK_EQ(bind1->deadman_ms, 500);
    CHECK_EQ(bind1->keepalive_ms, 150);
    CHECK(!bind1->rumble_supported);

    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return last_present && !presence_toasts.empty() && presence_toasts.back();
    }));

    // Second phone rejected with Busy while tx1 holds the active bind.
    auto bind2_busy = tx2.bind_controller(paired2->tv_id);
    CHECK(!bind2_busy.ok());
    CHECK_EQ(bind2_busy.error().code, std::string("busy"));

    // Start off-UI-thread UDP sender and stream 60 Hz input.
    CHECK(tx1.start_controller_sender(paired1->tv_id, *bind1));
    CHECK(tx1.controller_sender_active());

    for (int i = 0; i < 6; ++i) {
        GamepadState s{};
        s.buttons = GamepadButton::kA | GamepadButton::kRB;
        s.lt = 65535u;
        s.rt = static_cast<uint16_t>(128u * 257u);
        s.lx = static_cast<int16_t>(5000 + i * 2000);
        s.ly = -12000;
        tx1.update_controller_input(s);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return last_present && last_state.buttons == (GamepadButton::kA | GamepadButton::kRB) &&
               last_state.lt == 65535u && last_state.rt == 32896u && last_state.lx == 15000 &&
               last_state.ly == -12000;
    }));

    // Inject raw spoofed 44-byte "OXCI" packet with huge seq and corrupted MAC directly to UDP.
    {
        std::array<uint8_t, kControllerPacketBytes> spoof{};
        spoof[0] = 'O';
        spoof[1] = 'X';
        spoof[2] = 'C';
        spoof[3] = 'I';
        spoof[4] = kControllerWireVersion;
        spoof[5] = 0;
        spoof[8] = static_cast<uint8_t>(bind1->bind_id & 0xFFu);
        spoof[9] = static_cast<uint8_t>((bind1->bind_id >> 8) & 0xFFu);
        spoof[10] = static_cast<uint8_t>((bind1->bind_id >> 16) & 0xFFu);
        spoof[11] = static_cast<uint8_t>((bind1->bind_id >> 24) & 0xFFu);
        spoof[12] = 0xFFu;
        spoof[13] = 0xFFu;
        spoof[14] = 0xFFu;
        spoof[15] = 0x7Fu;  // huge seq 0x7FFFFFFF
        spoof[16] = static_cast<uint8_t>(GamepadButton::kY & 0xFFu);
        spoof[17] = static_cast<uint8_t>((GamepadButton::kY >> 8) & 0xFFu);
        int raw_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        CHECK(raw_fd >= 0);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(rx.bound_udp_port());
        ::inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
        (void)::sendto(raw_fd, spoof.data(), spoof.size(), 0,
                       reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        ::close(raw_fd);
    }

    // Legitimate input after spoof still succeeds (replay window NOT poisoned!).
    {
        GamepadState s{};
        s.buttons = GamepadButton::kX;
        s.rx = -20000;
        tx1.update_controller_input(s);
        CHECK(wait_until([&] {
            std::lock_guard<std::mutex> lock(obs_mu);
            return last_present && last_state.buttons == GamepadButton::kX &&
                   last_state.rx == -20000;
        }));
    }

    // Stop sender WITHOUT fast unbind to simulate sudden Wi-Fi drop -> 500 ms deadman zeros sticks.
    tx1.stop_controller_sender(false);
    CHECK(!tx1.controller_sender_active());
    clk.advance_ms(550);
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return last_present && gamepad_equal(last_state, GamepadState{});
    }));

    // Advance 5000 ms -> TV auto-unbinds cleanly and fires disconnect presence toast.
    clk.advance_ms(5100);
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return !last_present && presence_toasts.size() >= 2 && !presence_toasts.back();
    }));

    // Re-bind, start sender, push input, then stop_controller_sender(true):
    // verifies fast 3x authenticated kFlagUnbind disconnect AND <= 50 ms sender teardown!
    auto bind2 = tx1.bind_controller(paired1->tv_id);
    CHECK(bind2.ok());
    CHECK(tx1.start_controller_sender(paired1->tv_id, *bind2));
    {
        GamepadState s{};
        s.buttons = GamepadButton::kB;
        tx1.update_controller_input(s);
        CHECK(wait_until([&] {
            std::lock_guard<std::mutex> lock(obs_mu);
            return last_present && last_state.buttons == GamepadButton::kB;
        }));
    }
    const auto t_stop0 = std::chrono::steady_clock::now();
    tx1.stop_controller_sender(true);
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t_stop0)
                             .count();
    CHECK(stop_ms <= 50);
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return !last_present;
    }));

    // TCP controller_unbind cleans up cleanly as well.
    auto bind3 = tx1.bind_controller(paired1->tv_id);
    CHECK(bind3.ok());
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return last_present;
    }));
    auto unb3 = tx1.unbind_controller(paired1->tv_id, bind3->bind_id);
    CHECK(unb3.ok());
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return !last_present;
    }));

    // Pause clears active controller bind immediately.
    auto bind4 = tx1.bind_controller(paired1->tv_id);
    CHECK(bind4.ok());
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return last_present;
    }));
    rx.set_paused(true);
    CHECK(wait_until([&] {
        std::lock_guard<std::mutex> lock(obs_mu);
        return !last_present;
    }));

    rx.stop();
    rx.set_controller_input_callback({});
}

// 17. Falsifying PR #138 review regressions:
//     (a) Blocker 2: wipe_all(), unpair_peer(), and set_controller_input_callback() complete in
//         < 200 ms even while worker_ is blocked in wait_for_main_task(1200 ms) with no poll_main() pump.
//     (b) Blocker 3: 5000 ms expiry during a rejected controller_bind still emits present=false
//         and disconnect presence toast cleanly.
//     (c) Medium 4: forget_tv(tv_id) stops an active UDP sender targeting tv_id (and leaves
//         sender running when forgetting a different tv_id).
static void test_e2e_wireless_controller_review_regressions() {
    auto wait_until = [](auto pred, int timeout_ms = 1000) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return pred();
    };

    // (a) Blocker 2: < 200 ms completion of set_controller_input_callback / unpair_peer / wipe_all
    //     while a MainTask is parked with NO poll_main() pump!
    {
        TempDir rx_dir("stall-rx"), tx_dir("stall-tx");
        storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
        MockClock clk(600000, 1798573260);
        PosixCompanionService rx(rx_fs, clk);
        PosixCompanionService tx(tx_fs, clk);

        std::atomic<bool> pad_present{false};
        rx.set_controller_input_callback(
            [&](const GamepadState &, bool present, const std::string &) {
                pad_present.store(present, std::memory_order_release);
            });

        auto cfg = loopback_config("Stall TV");
        cfg.capabilities = caps::kController;
        cfg.main_dispatch_timeout_ms = 1200;
        CHECK(rx.start_receiver(cfg, default_ready_handler()));

        std::string tv_id;
        std::string peer_id;
        {
            MainPump pump(rx);
            auto pin = rx.open_pairing();
            auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin.pin,
                                          pin.fingerprint, "Phone");
            CHECK(paired.ok());
            tv_id = paired->tv_id;
            peer_id = rx.paired_peers()[0].device_id;
            auto bind = tx.bind_controller(tv_id);
            CHECK(bind.ok());
            CHECK(wait_until([&] { return pad_present.load(std::memory_order_acquire); }));
        }
        // MainPump stopped: no poll_main() pump is running!
        // Park worker_ in wait_for_main_task(1200 ms) via Status RPC from another thread.
        std::thread parked_status([&] { (void)tx.query_status(tv_id, 2000); });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        // 1. set_controller_input_callback must NOT stall 1200 ms.
        auto t0 = std::chrono::steady_clock::now();
        rx.set_controller_input_callback(
            [&](const GamepadState &, bool present, const std::string &) {
                pad_present.store(present, std::memory_order_release);
            });
        auto cb_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
        CHECK(cb_ms < 200);

        // 2. unpair_peer must NOT stall 1200 ms and must unbind active controller immediately.
        auto t1 = std::chrono::steady_clock::now();
        CHECK(rx.unpair_peer(peer_id));
        auto unpair_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t1)
                             .count();
        CHECK(unpair_ms < 200);
        CHECK(!pad_present.load(std::memory_order_acquire));
        parked_status.join();

        // 3. Re-pair, park worker_ in wait_for_main_task(1200 ms) again, verify wipe_all() < 200 ms!
        {
            MainPump pump(rx);
            auto pin = rx.open_pairing(true);
            auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin.pin,
                                          pin.fingerprint, "Phone");
            CHECK(paired.ok());
            tv_id = paired->tv_id;
            auto bind = tx.bind_controller(tv_id);
            CHECK(bind.ok());
            CHECK(wait_until([&] { return pad_present.load(std::memory_order_acquire); }));
        }
        std::thread parked_status2([&] { (void)tx.query_status(tv_id, 2000); });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        auto t2 = std::chrono::steady_clock::now();
        rx.wipe_all();
        auto wipe_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t2)
                           .count();
        CHECK(wipe_ms < 200);
        CHECK(!pad_present.load(std::memory_order_acquire));
        parked_status2.join();
        rx.stop();
        rx.set_controller_input_callback({});
    }

    // (b) Blocker 3: 5000 ms expiry during a rejected controller_bind emits present=false + toast!
    {
        TempDir rx_dir("expbind-rx"), tx_dir("expbind-tx");
        storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
        MockClock clk(700000, 1798573260);
        PosixCompanionService rx(rx_fs, clk);
        PosixCompanionService tx(tx_fs, clk);

        std::mutex obs_mu;
        bool pad_present = false;
        int disconnect_toasts = 0;
        std::atomic<bool> trigger_expiry_on_check{false};

        rx.set_controller_input_callback(
            [&](const GamepadState &, bool present, const std::string &) {
                std::lock_guard<std::mutex> lock(obs_mu);
                pad_present = present;
            });

        auto cfg = loopback_config("Expiry TV");
        cfg.capabilities = caps::kController;
        auto h = default_ready_handler();
        h.check_controller_bind_eligible = [&]() {
            if (trigger_expiry_on_check.load(std::memory_order_acquire)) {
                // Advance clock right inside ControllerBindCheck so worker_loop()'s top-of-loop
                // tick did NOT expire yet, reproducing the exact expiry-during-rejected-bind race.
                clk.advance_ms(kControllerAutoUnbindMs + 100);
                return ControllerBindEligibility{true, false, true};  // NotSignedIn rejection
            }
            return ControllerBindEligibility{true, true, true};
        };
        h.on_controller_presence_changed = [&](bool connected, const std::string &) {
            std::lock_guard<std::mutex> lock(obs_mu);
            if (!connected) ++disconnect_toasts;
        };

        CHECK(rx.start_receiver(cfg, std::move(h)));
        MainPump pump(rx);

        auto pin = rx.open_pairing();
        auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin.pin, pin.fingerprint,
                                      "Phone");
        CHECK(paired.ok());

        auto bind1 = tx.bind_controller(paired->tv_id);
        CHECK(bind1.ok());
        CHECK(wait_until([&] {
            std::lock_guard<std::mutex> lock(obs_mu);
            return pad_present;
        }));

        trigger_expiry_on_check.store(true, std::memory_order_release);
        auto bind2 = tx.bind_controller(paired->tv_id);
        CHECK(!bind2.ok());
        CHECK_EQ(bind2.error().code, std::string("not_signed_in"));

        CHECK(wait_until([&] {
            std::lock_guard<std::mutex> lock(obs_mu);
            return !pad_present && disconnect_toasts == 1;
        }));

        rx.stop();
        rx.set_controller_input_callback({});
    }

    // (c) Medium 4: forget_tv(tv_id) stops an active UDP controller sender targeting tv_id.
    {
        TempDir rx_dir("forget-rx"), tx_dir("forget-tx");
        storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
        MockClock clk(800000, 1798573260);
        PosixCompanionService rx(rx_fs, clk);
        PosixCompanionService tx(tx_fs, clk);

        std::atomic<bool> pad_present{false};
        rx.set_controller_input_callback(
            [&](const GamepadState &, bool present, const std::string &) {
                pad_present.store(present, std::memory_order_release);
            });

        auto cfg = loopback_config("Forget TV");
        cfg.capabilities = caps::kController;
        CHECK(rx.start_receiver(cfg, default_ready_handler()));
        MainPump pump(rx);

        auto pin = rx.open_pairing();
        auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin.pin, pin.fingerprint,
                                      "Phone");
        CHECK(paired.ok());
        auto bind = tx.bind_controller(paired->tv_id);
        CHECK(bind.ok());
        CHECK(tx.start_controller_sender(paired->tv_id, *bind));
        CHECK(tx.controller_sender_active());
        CHECK(wait_until([&] { return pad_present.load(std::memory_order_acquire); }));

        // Forgetting an unrelated tv_id keeps the active sender running.
        CHECK(!tx.forget_tv("0000000000000000"));
        CHECK(tx.controller_sender_active());

        // Forgetting the target tv_id stops the sender, cleanses sender_key_, and unbinds TV.
        CHECK(tx.forget_tv(paired->tv_id));
        CHECK(!tx.controller_sender_active());
        CHECK(wait_until([&] { return !pad_present.load(std::memory_order_acquire); }));

        rx.stop();
        rx.set_controller_input_callback({});
    }

    // 4. [PR #139 P3-5] When TV reports has_free_slot == false, bind_controller() propagates
    //    error code "slots_full" so the UI maps it to "No free controller slot on TV".
    {
        TempDir rx_dir("slots-rx"), tx_dir("slots-tx");
        storage::FileStorage rx_fs(rx_dir.path), tx_fs(tx_dir.path);
        MockClock clk(850000, 1798573300);
        PosixCompanionService rx(rx_fs, clk);
        PosixCompanionService tx(tx_fs, clk);

        auto cfg = loopback_config("Full Slots TV");
        cfg.capabilities = caps::kController;
        auto handler = default_ready_handler();
        handler.check_controller_bind_eligible = [] {
            ControllerBindEligibility e;
            e.receiver_enabled = true;
            e.signed_in = true;
            e.has_free_slot = false;
            return e;
        };
        CHECK(rx.start_receiver(cfg, handler));
        MainPump pump(rx);

        auto pin = rx.open_pairing();
        auto paired = tx.pair_with_tv("127.0.0.1", rx.bound_tcp_port(), pin.pin, pin.fingerprint,
                                      "Phone");
        CHECK(paired.ok());
        auto bind = tx.bind_controller(paired->tv_id);
        CHECK(!bind.ok());
        CHECK_EQ(bind.error().code, std::string("slots_full"));
        CHECK_EQ(std::string(controller_bind_error_message_key(bind.error().code)),
                 std::string("No free controller slot on TV"));

        rx.stop();
    }
}

int main() {
    test_e2e_discovery();
    test_e2e_pairing_and_mitm_and_perms();
    test_e2e_bruteforce_lockout();
    test_e2e_tamper_and_replay();
    test_e2e_dos_malformed_frames();
    test_e2e_slowloris_resilience();
    test_e2e_pause_resume_and_fd_hygiene();
    test_e2e_wipe_immediate_rejection();
    test_e2e_remote_retry_after_overflow_clamped();
    test_e2e_discovery_refreshes_paired_tv_endpoint();
    test_e2e_outbound_rpc_cancellation();
    test_e2e_approval_full_flow_and_controller_bind();
    test_e2e_approval_security_antispam_and_cancel();
    test_e2e_approval_fast_shutdown_and_wipe_persist();
    test_e2e_wireless_controller_udp_and_deadman();
    test_e2e_wireless_controller_review_regressions();
    if (g_fail) {
        fprintf(stderr, "companion-socket-e2e: %d/%d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("companion-socket-e2e: %d checks passed\n", g_checks);
    return 0;
}
