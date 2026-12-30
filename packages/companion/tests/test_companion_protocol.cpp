// Exhaustive pure-logic & adapter unit tests for Wireless Phone Controller companion protocol:
//  1. Canonical signing & HMAC-SHA256 tamper rejection (every field)
//  2. Pairing PIN lifecycle (format, 180s TTL, single-use invalidation, modal close, handshake TTL)
//  3. Brute-force lockout (5-fail/30s lockout, PIN+key rotation, modal reopen persistence)
//  4. Replay & timestamp defense (monotonic seq, 64-nonce ring, +/-300s clock, unsynced TV fallback)
//  5. Pairing URI (openxcloud-cast://v1 & openxcloud-ctrl://v1) & discovery sanitization/dedup/15s TTL
//  6. CompanionStore (32 KiB cap, O_NOFOLLOW symlink rejection, malformed JSON, 0600 mode),
//     OpenSSL X25519 RFC 7748 + low-order point rejection, wire framing (incl. legacy cast_*
//     rejection & Ack reply), LAN ioctl & redaction.
//  7. 1-click TV approval handshake & anti-spam cooldowns.
//  8. Wireless Phone Controller binary "OXCI" codec, key derivation, deadman & bind state machine.
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "companion_crypto.hpp"
#include "companion_lan_addrs.hpp"
#include "companion_store.hpp"
#include "companion_wire.hpp"
#include "fake_ports.hpp"
#include "file_storage.hpp"
#include "application/companion_protocol.hpp"
#include "application/diagnostics_redaction.hpp"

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

std::string make_temp_dir(const char *tag) {
    std::string tmpl = std::string("/tmp/xc-comp-unit-") + tag + "-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char *dir = ::mkdtemp(buf.data());
    return dir ? std::string(dir) : std::string();
}

void remove_tree_simple(const std::string &dir, const std::vector<std::string> &files) {
    for (const auto &f : files) ::unlink((dir + "/" + f).c_str());
    ::rmdir(dir.c_str());
}

// Helper: executes a full protocol-level pairing handshake against CompanionReceiverState.
bool run_protocol_pairing(const CryptoOps &crypto, CompanionReceiverState &rx, int64_t now_ms,
                          int64_t now_unix_s, const std::string &device_id,
                          const std::string &device_label, const std::string &pin,
                          const std::string &expected_fp, std::string &shared_secret_out,
                          StatusCode &status_out, int *retry_after_out = nullptr) {
    shared_secret_out.clear();
    status_out = StatusCode::Ok;
    if (retry_after_out) *retry_after_out = 0;

    KeyPair phone_kp{};
    PairRequestMessage req;
    if (!build_pair_request(crypto, device_id, device_label, phone_kp, req)) {
        status_out = StatusCode::InternalError;
        return false;
    }

    auto ch = rx.handle_pair_request(crypto, now_ms, req);
    if (ch.status != StatusCode::Ok) {
        status_out = ch.status;
        if (retry_after_out) *retry_after_out = ch.retry_after_s;
        return false;
    }

    PairConfirmMessage confirm;
    std::array<uint8_t, kKeyBytes> pair_key{};
    StatusCode err = StatusCode::Ok;
    if (!build_pair_confirm(crypto, phone_kp, device_id, req.nonce_p, pin, expected_fp,
                            ch.challenge, confirm, pair_key, err)) {
        status_out = err;
        return false;
    }

    auto comp = rx.handle_pair_confirm(crypto, now_ms, now_unix_s, confirm);
    if (comp.status != StatusCode::Ok) {
        status_out = comp.status;
        if (retry_after_out) *retry_after_out = comp.retry_after_s;
        return false;
    }

    if (!verify_pair_complete(crypto, phone_kp, device_id, req.nonce_p, ch.challenge, pair_key,
                              comp.complete, shared_secret_out)) {
        status_out = StatusCode::AuthFailed;
        return false;
    }
    return true;
}

}  // namespace

// 1. Canonical signing & MAC verification (every field tamper check).
static void test_canonical_signing_and_tamper() {
    const CryptoOps crypto = openssl_crypto_ops();
    const std::string secret(64, 'a');

    AuthEnvelope env;
    env.version = kProtocolVersion;
    env.type = MessageType::ControllerUnbind;
    env.device_id = "0123456789abcdef";
    env.ts = 1798573260;
    env.seq = 42;
    env.nonce = "9f8e7d6c5b4a39281716151413121110";
    env.bind_id = 0x12345678u;

    CHECK_EQ(canonical_payload(env), std::string("305419896"));
    CHECK_EQ(canonical_signing_input(env),
             std::string("oxc-v1\ncontroller_unbind\n0123456789abcdef\n1798573260\n42\n"
                         "9f8e7d6c5b4a39281716151413121110\n305419896"));

    AuthEnvelope status_env = env;
    status_env.type = MessageType::Status;
    CHECK_EQ(canonical_payload(status_env), std::string(""));
    CHECK_EQ(canonical_signing_input(status_env),
             std::string("oxc-v1\nstatus\n0123456789abcdef\n1798573260\n42\n"
                         "9f8e7d6c5b4a39281716151413121110\n"));

    CHECK(sign_envelope(crypto, secret, env));
    CHECK(is_valid_key_hex(env.hmac));
    CHECK(verify_envelope_hmac(crypto, secret, env));

    // Bit flip in EVERY single signed field MUST fail verification.
    {
        AuthEnvelope t = env;
        t.type = MessageType::ControllerBind;
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        AuthEnvelope t = env;
        t.device_id[0] = '1';
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        AuthEnvelope t = env;
        t.ts += 1;
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        AuthEnvelope t = env;
        t.seq += 1;
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        AuthEnvelope t = env;
        t.nonce[0] = (t.nonce[0] == 'a') ? 'b' : 'a';
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        AuthEnvelope t = env;
        t.bind_id += 1u;
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        AuthEnvelope t = env;
        t.hmac[0] = (t.hmac[0] == '0') ? '1' : '0';
        CHECK(!verify_envelope_hmac(crypto, secret, t));
    }
    {
        std::string wrong_secret(64, 'b');
        CHECK(!verify_envelope_hmac(crypto, wrong_secret, env));
    }
}

// 2. Pairing PIN lifecycle: format, 180s TTL, single-use invalidation, modal close, handshake TTL.
static void test_pairing_pin_lifecycle() {
    const CryptoOps crypto = openssl_crypto_ops();
    CHECK(is_valid_pin("000000"));
    CHECK(is_valid_pin("482917"));
    CHECK(!is_valid_pin("12345"));
    CHECK(!is_valid_pin("1234567"));
    CHECK(!is_valid_pin("12345a"));
    CHECK(!is_valid_pin("123 45"));

    for (int i = 0; i < 32; ++i) {
        const std::string p = generate_pin(crypto);
        CHECK(is_valid_pin(p));
    }

    // 180s expiry rejects late PairConfirm and PairRequest.
    {
        CompanionReceiverState rx;
        rx.configure("1122334455667788", "Living Room TV", caps::kController);
        const auto info = rx.open_pairing(crypto, 1000, "192.168.1.42", kDefaultPort);
        CHECK(info.active);
        CHECK(is_valid_pin(info.pin));
        CHECK(is_valid_fingerprint(info.fingerprint));
        CHECK_EQ(info.expires_in_ms, kPinTtlMs);
        CHECK(!info.qr_uri.empty());

        // Start PairRequest at t=1000, then let 180s expire before PairConfirm.
        KeyPair phone_kp{};
        PairRequestMessage req;
        CHECK(build_pair_request(crypto, "a1b2c3d4e5f60718", "Phone", phone_kp, req));
        auto ch = rx.handle_pair_request(crypto, 1000, req);
        CHECK(ch.status == StatusCode::Ok);

        PairConfirmMessage confirm;
        std::array<uint8_t, kKeyBytes> pair_key{};
        StatusCode err = StatusCode::Ok;
        CHECK(build_pair_confirm(crypto, phone_kp, req.device_id, req.nonce_p, info.pin,
                                 info.fingerprint, ch.challenge, confirm, pair_key, err));
        auto late = rx.handle_pair_confirm(crypto, 1000 + kPinTtlMs, 1798573260, confirm);
        CHECK(late.status == StatusCode::PairingClosed);
        CHECK(!rx.pairing_info(1000 + kPinTtlMs, "192.168.1.42", kDefaultPort).active);
    }

    // Handshake 30s TTL expires pending slot even while PIN is still alive.
    {
        CompanionReceiverState rx;
        rx.configure("1122334455667788", "Living Room TV", caps::kController);
        const auto info = rx.open_pairing(crypto, 1000, "192.168.1.42", kDefaultPort);
        KeyPair phone_kp{};
        PairRequestMessage req;
        CHECK(build_pair_request(crypto, "a1b2c3d4e5f60718", "Phone", phone_kp, req));
        auto ch = rx.handle_pair_request(crypto, 1000, req);
        CHECK(ch.status == StatusCode::Ok);

        PairConfirmMessage confirm;
        std::array<uint8_t, kKeyBytes> pair_key{};
        StatusCode err = StatusCode::Ok;
        CHECK(build_pair_confirm(crypto, phone_kp, req.device_id, req.nonce_p, info.pin,
                                 info.fingerprint, ch.challenge, confirm, pair_key, err));
        auto expired_hs = rx.handle_pair_confirm(crypto, 1000 + kHandshakeTtlMs, 1798573260, confirm);
        CHECK(expired_hs.status == StatusCode::AuthFailed);
        CHECK(rx.is_pairing_open(1000 + kHandshakeTtlMs));  // PIN itself still open
    }

    // Single-use invalidation: after 1 successful pair, old PIN is immediately invalidated.
    {
        CompanionReceiverState rx;
        rx.configure("1122334455667788", "Living Room TV", caps::kController);
        const auto info = rx.open_pairing(crypto, 2000, "192.168.1.42", kDefaultPort);
        std::string secret;
        StatusCode st = StatusCode::Ok;
        CHECK(run_protocol_pairing(crypto, rx, 2000, 1798573260, "a1b2c3d4e5f60718", "Phone 1",
                                   info.pin, info.fingerprint, secret, st));
        CHECK(is_valid_key_hex(secret));
        CHECK_EQ(rx.paired_peers().size(), size_t{1});
        CHECK(!rx.is_pairing_open(2001));

        // Second phone attempting to reuse the same PIN fails immediately.
        std::string secret2;
        StatusCode st2 = StatusCode::Ok;
        CHECK(!run_protocol_pairing(crypto, rx, 2001, 1798573261, "b1b2c3d4e5f60718", "Phone 2",
                                    info.pin, "", secret2, st2));
        CHECK(st2 == StatusCode::PairingClosed);
    }

    // Closing modal immediately clears active PIN and rejects in-flight confirm.
    {
        CompanionReceiverState rx;
        rx.configure("1122334455667788", "Living Room TV", caps::kController);
        const auto info = rx.open_pairing(crypto, 3000, "192.168.1.42", kDefaultPort);
        KeyPair phone_kp{};
        PairRequestMessage req;
        CHECK(build_pair_request(crypto, "a1b2c3d4e5f60718", "Phone", phone_kp, req));
        auto ch = rx.handle_pair_request(crypto, 3000, req);
        CHECK(ch.status == StatusCode::Ok);

        rx.close_pairing(crypto);
        CHECK(!rx.is_pairing_open(3001));
        CHECK(rx.pairing_info(3001, "192.168.1.42", kDefaultPort).pin.empty());

        PairConfirmMessage confirm;
        std::array<uint8_t, kKeyBytes> pair_key{};
        StatusCode err = StatusCode::Ok;
        CHECK(build_pair_confirm(crypto, phone_kp, req.device_id, req.nonce_p, info.pin,
                                 info.fingerprint, ch.challenge, confirm, pair_key, err));
        auto closed_res = rx.handle_pair_confirm(crypto, 3001, 1798573260, confirm);
        CHECK(closed_res.status == StatusCode::PairingClosed);
    }

    // Explicit rotate=true ("New PIN") immediately rotates PIN and keypair, invalidating old PIN.
    {
        CompanionReceiverState rx;
        rx.configure("1122334455667788", "Living Room TV", caps::kController);
        const auto first = rx.open_pairing(crypto, 4000, "192.168.1.42", kDefaultPort, false);
        const auto rotated = rx.open_pairing(crypto, 4100, "192.168.1.42", kDefaultPort, true);
        CHECK(rotated.active);
        CHECK(rotated.pin != first.pin);
        CHECK(rotated.fingerprint != first.fingerprint);
        std::string secret;
        StatusCode st = StatusCode::Ok;
        CHECK(!run_protocol_pairing(crypto, rx, 4100, 1798573260, "a1b2c3d4e5f60718", "Phone",
                                    first.pin, "", secret, st));
        CHECK(st == StatusCode::AuthFailed);
        CHECK(run_protocol_pairing(crypto, rx, 4200, 1798573261, "a1b2c3d4e5f60718", "Phone",
                                   rotated.pin, rotated.fingerprint, secret, st));
    }

    // Pairing cap (kMaxPairedDevices = 8): 9th device evicts oldest paired_at_s.
    {
        CompanionReceiverState rx;
        rx.configure("1122334455667788", "Living Room TV", caps::kController);
        for (size_t i = 0; i < kMaxPairedDevices + 1; ++i) {
            const auto info = rx.open_pairing(crypto, 5000 + static_cast<int64_t>(i) * 100,
                                              "192.168.1.42", kDefaultPort, true);
            char id_buf[17];
            snprintf(id_buf, sizeof(id_buf), "aa000000000000%02zu", i);
            std::string secret;
            StatusCode st = StatusCode::Ok;
            CHECK(run_protocol_pairing(crypto, rx, 5000 + static_cast<int64_t>(i) * 100,
                                       1798573200 + static_cast<int64_t>(i), id_buf, "Phone",
                                       info.pin, info.fingerprint, secret, st));
        }
        const auto peers = rx.paired_peers();
        CHECK_EQ(peers.size(), kMaxPairedDevices);
        bool has_oldest = false;
        bool has_newest = false;
        for (const auto &p : peers) {
            if (p.device_id == "aa00000000000000") has_oldest = true;
            if (p.device_id == "aa00000000000008") has_newest = true;
        }
        CHECK(!has_oldest);
        CHECK(has_newest);
    }
}

// 3. Brute-force lockout: 4 AuthFailed, 5th triggers 30s LockedOut + PIN rotation, persists across
//    close/reopen, after 30s old PIN fails while rotated PIN succeeds.
static void test_bruteforce_lockout_and_rotation() {
    const CryptoOps crypto = openssl_crypto_ops();
    CompanionReceiverState rx;
    rx.configure("1122334455667788", "Living Room TV", caps::kController);
    const auto initial = rx.open_pairing(crypto, 10000, "192.168.1.42", kDefaultPort);
    const std::string wrong_pin = (initial.pin == "000000") ? "999999" : "000000";

    for (int i = 0; i < 4; ++i) {
        std::string secret;
        StatusCode st = StatusCode::Ok;
        CHECK(!run_protocol_pairing(crypto, rx, 10000 + i * 100, 1798573260, "a1b2c3d4e5f60718",
                                    "Attacker", wrong_pin, "", secret, st));
        CHECK(st == StatusCode::AuthFailed);
    }

    // 5th wrong PIN triggers 30s lockout + immediate PIN & keypair rotation.
    std::string secret;
    StatusCode st = StatusCode::Ok;
    int retry_s = 0;
    CHECK(!run_protocol_pairing(crypto, rx, 10500, 1798573260, "a1b2c3d4e5f60718", "Attacker",
                                wrong_pin, "", secret, st, &retry_s));
    CHECK(st == StatusCode::LockedOut);
    CHECK_EQ(retry_s, 30);

    const auto during = rx.pairing_info(10600, "192.168.1.42", kDefaultPort);
    CHECK(during.locked_out);
    CHECK(during.lockout_remaining_ms > 29000);
    CHECK(during.active);
    CHECK(is_valid_pin(during.pin));
    CHECK(during.pin != initial.pin);
    CHECK(during.fingerprint != initial.fingerprint);

    // Valid attempt with newly rotated PIN during lockout MUST fail with LockedOut.
    CHECK(!run_protocol_pairing(crypto, rx, 20000, 1798573270, "b1b2c3d4e5f60718", "Owner",
                                during.pin, during.fingerprint, secret, st, &retry_s));
    CHECK(st == StatusCode::LockedOut);
    CHECK(retry_s >= 20 && retry_s <= 21);

    // Closing and reopening modal during lockout MUST NOT bypass the 30s lockout.
    rx.close_pairing(crypto);
    const auto reopened = rx.open_pairing(crypto, 25000, "192.168.1.42", kDefaultPort);
    CHECK(reopened.locked_out);
    CHECK(!run_protocol_pairing(crypto, rx, 25000, 1798573275, "b1b2c3d4e5f60718", "Owner",
                                reopened.pin, reopened.fingerprint, secret, st, &retry_s));
    CHECK(st == StatusCode::LockedOut);

    // After 30s lockout expires (t = 10500 + 30000 = 40500): old PIN fails, rotated PIN succeeds!
    const auto after = rx.pairing_info(40500, "192.168.1.42", kDefaultPort);
    CHECK(!after.locked_out);
    CHECK(after.active);
    CHECK(!run_protocol_pairing(crypto, rx, 40500, 1798573290, "b1b2c3d4e5f60718", "Owner",
                                initial.pin, "", secret, st));
    CHECK(st == StatusCode::AuthFailed);
    CHECK(run_protocol_pairing(crypto, rx, 40600, 1798573291, "b1b2c3d4e5f60718", "Owner",
                               after.pin, after.fingerprint, secret, st));
    CHECK(st == StatusCode::Ok);
    CHECK(is_valid_key_hex(secret));
}

// 4. Replay & timestamp protection (seq, 64-nonce ring, +/-300s clock, unsynced TV fallback).
static void test_replay_and_timestamp_protection() {
    const CryptoOps crypto = openssl_crypto_ops();
    CompanionReceiverState rx;
    rx.configure("1122334455667788", "TV", caps::kController);
    const auto info = rx.open_pairing(crypto, 1000, "192.168.1.42", kDefaultPort);
    std::string secret;
    StatusCode pair_st = StatusCode::Ok;
    CHECK(run_protocol_pairing(crypto, rx, 1000, 1798573260, "a1b2c3d4e5f60718", "Phone",
                               info.pin, info.fingerprint, secret, pair_st));

    const int64_t now_s = 1798573260;
    auto make_signed = [&](MessageType type, uint64_t seq, int64_t ts, const std::string &nonce) {
        AuthEnvelope env;
        env.version = kProtocolVersion;
        env.type = type;
        env.device_id = "a1b2c3d4e5f60718";
        env.ts = ts;
        env.seq = seq;
        env.nonce = nonce;
        CHECK(sign_envelope(crypto, secret, env));
        return env;
    };

    auto nonce_for = [](uint64_t n) {
        char buf[33];
        snprintf(buf, sizeof(buf), "%032llx", static_cast<unsigned long long>(n));
        return std::string(buf);
    };

    // seq == 0 rejected.
    CHECK(rx.verify_command(crypto, now_s, make_signed(MessageType::Status, 0, now_s, nonce_for(0)))
              .status == StatusCode::ReplayRejected);

    // Tampered HMAC MUST fail with Unauthorized and MUST NOT advance last_seq or nonce ring.
    {
        AuthEnvelope bad = make_signed(MessageType::Status, 10, now_s, nonce_for(10));
        bad.hmac[0] = (bad.hmac[0] == '0') ? '1' : '0';
        CHECK(rx.verify_command(crypto, now_s, bad).status == StatusCode::Unauthorized);
    }

    // Clock skew > 300s rejected when TV clock is synced; MUST NOT mutate replay state.
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 10, now_s - 301, nonce_for(10)))
              .status == StatusCode::ClockSkew);
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 10, now_s + 301, nonce_for(10)))
              .status == StatusCode::ClockSkew);

    // Exact +/-300s boundary succeeds, and seq 10 / nonce 10 were NOT polluted by earlier failures.
    auto ok10 = rx.verify_command(crypto, now_s,
                                  make_signed(MessageType::Status, 10, now_s - 300, nonce_for(10)));
    CHECK(ok10.status == StatusCode::Ok);
    CHECK(ok10.store_dirty);

    // seq == last_seq rejected; seq < last_seq rejected.
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 10, now_s, nonce_for(11)))
              .status == StatusCode::ReplayRejected);
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 9, now_s, nonce_for(12)))
              .status == StatusCode::ReplayRejected);

    // Duplicate nonce rejected even with strictly higher seq!
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 11, now_s, nonce_for(10)))
              .status == StatusCode::ReplayRejected);

    // Unsynced TV clock (now < 1700000000): skips wall-clock skew, enforces strict seq + nonce.
    CHECK(rx.verify_command(crypto, 1000,
                            make_signed(MessageType::Status, 11, 1798573260, nonce_for(11)))
              .status == StatusCode::Ok);
    CHECK(rx.verify_command(crypto, 1000,
                            make_signed(MessageType::Status, 11, 1798573260, nonce_for(99)))
              .status == StatusCode::ReplayRejected);
    CHECK(rx.verify_command(crypto, 1000,
                            make_signed(MessageType::Status, 12, 1798573260, nonce_for(11)))
              .status == StatusCode::ReplayRejected);

    // 64-nonce ring capacity: fill 64 distinct nonces (starting at seq 100) and verify all 64
    // are rejected if reused, while the 65th evicts only the oldest entry.
    for (uint64_t i = 0; i < kNonceRingSize; ++i) {
        CHECK(rx.verify_command(crypto, now_s,
                                make_signed(MessageType::Status, 100 + i, now_s,
                                            nonce_for(1000 + i)))
                  .status == StatusCode::Ok);
    }
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 200, now_s, nonce_for(1000)))
              .status == StatusCode::ReplayRejected);
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 200, now_s,
                                        nonce_for(1000 + kNonceRingSize - 1)))
              .status == StatusCode::ReplayRejected);
    // Insert one fresh nonce to evict nonce_for(1000).
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 201, now_s, nonce_for(5000)))
              .status == StatusCode::Ok);
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 202, now_s, nonce_for(1000)))
              .status == StatusCode::Ok);

    // Reserved v2 command: bad HMAC -> Unauthorized (no oracle), valid HMAC -> Unsupported.
    {
        AuthEnvelope v2 = make_signed(MessageType::CouchJoin, 203, now_s, nonce_for(5001));
        AuthEnvelope v2_bad = v2;
        v2_bad.hmac[0] = (v2_bad.hmac[0] == 'a') ? 'b' : 'a';
        CHECK(rx.verify_command(crypto, now_s, v2_bad).status == StatusCode::Unauthorized);
        CHECK(rx.verify_command(crypto, now_s, v2).status == StatusCode::Unsupported);
    }

    // Authenticated Unpair removes peer immediately.
    auto unpair = rx.verify_command(crypto, now_s,
                                    make_signed(MessageType::Unpair, 204, now_s, nonce_for(5002)));
    CHECK(unpair.status == StatusCode::Ok);
    CHECK(unpair.peer_unpaired);
    CHECK(rx.paired_peers().empty());
    CHECK(rx.verify_command(crypto, now_s,
                            make_signed(MessageType::Status, 205, now_s, nonce_for(5003)))
              .status == StatusCode::Unauthorized);
}

// 5. openxcloud-cast://v1 & openxcloud-ctrl://v1 URI & discovery sanitization/dedup/15s TTL.
static void test_uri_and_discovery() {
    PairingUri in{"192.168.1.42", 47961, "0123456789abcdef", "482917", "deadbeef01234567"};
    const std::string encoded = encode_pairing_uri(in);
    CHECK_EQ(encoded,
             std::string("openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&"
                         "pin=482917&fp=deadbeef01234567"));

    PairingUri out;
    CHECK(parse_pairing_uri(encoded, out));
    CHECK_EQ(out.host, in.host);
    CHECK_EQ(out.port, in.port);
    CHECK_EQ(out.tv_id, in.tv_id);
    CHECK_EQ(out.pin, in.pin);
    CHECK_EQ(out.fingerprint, in.fingerprint);

    // Also accept forward-compatible openxcloud-ctrl://v1 scheme.
    PairingUri ctrl_out;
    CHECK(parse_pairing_uri(
        "openxcloud-ctrl://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&"
        "pin=482917&fp=deadbeef01234567",
        ctrl_out));
    CHECK_EQ(ctrl_out.host, in.host);
    CHECK_EQ(ctrl_out.port, in.port);
    CHECK_EQ(ctrl_out.tv_id, in.tv_id);
    CHECK_EQ(ctrl_out.pin, in.pin);
    CHECK_EQ(ctrl_out.fingerprint, in.fingerprint);

    // Optional fp omitted.
    PairingUri no_fp_in{"10.0.0.5", 12345, "abcdef0123456789", "000123", ""};
    const std::string no_fp_uri = encode_pairing_uri(no_fp_in);
    CHECK(parse_pairing_uri(no_fp_uri, out));
    CHECK(out.fingerprint.empty());
    CHECK_EQ(out.port, uint16_t{12345});

    // Manual IP[:port] parser.
    std::string host;
    uint16_t port = 0;
    CHECK(parse_manual_host_port("192.168.1.42", host, port));
    CHECK_EQ(host, std::string("192.168.1.42"));
    CHECK_EQ(port, kDefaultPort);
    CHECK(parse_manual_host_port(" 10.0.0.9:48123 ", host, port));
    CHECK_EQ(host, std::string("10.0.0.9"));
    CHECK_EQ(port, uint16_t{48123});
    CHECK(!parse_manual_host_port("", host, port));
    CHECK(!parse_manual_host_port("192.168.1.42:0", host, port));
    CHECK(!parse_manual_host_port("192.168.1.42:65536", host, port));
    CHECK(!parse_manual_host_port("192.168.1.42:47961:1", host, port));
    CHECK(!parse_manual_host_port("example.com:47961", host, port));
    CHECK(!parse_manual_host_port("192.168.1.999", host, port));

    // Reject bad scheme, non-IPv4, port 0, port > 65535, bad PIN, bad fp, control chars, oversize.
    const char *bad_uris[] = {
        "http://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v2?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=tv.local&p=47961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.01.42&p=47961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.999&p=47961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.42&p=0&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.42&p=65536&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.42&p=047961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=48291",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=48291a",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789ABCDEF&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917&fp=DEADBEEF01234567",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917&fp=short",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917&fp=",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917&extra=1",
        "openxcloud-cast://v1?h=192.168.1.42&h=10.0.0.1&p=47961&id=0123456789abcdef&pin=482917",
        "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917\n",
    };
    for (const char *u : bad_uris) {
        CHECK(!parse_pairing_uri(u, out));
    }
    std::string oversized = encoded + "&pad=" + std::string(300, 'a');
    CHECK(!parse_pairing_uri(oversized, out));

    // Discovery deduplication, label sanitization and 15s TTL pruning.
    DiscoveryTable table;
    DiscoverReplyMessage r1;
    r1.tv_id = "1122334455667788";
    r1.label = "  \x01Living\nRoom\x7fTV 0123456789abcdefghijklmnopqrstuvwxyz  ";
    r1.tcp_port = 47961;
    r1.caps = caps::kController;
    r1.pairing_open = false;

    CHECK(table.observe(r1, "192.168.1.42", 1000));
    CHECK_EQ(table.entries().size(), size_t{1});
    CHECK(table.entries()[0].label.size() <= kMaxLabelBytes);
    CHECK(!has_control_or_nul(table.entries()[0].label));
    CHECK_EQ(table.entries()[0].host, std::string("192.168.1.42"));

    // Same tv_id updates in place (deduplication).
    r1.pairing_open = true;
    r1.tcp_port = 47999;
    CHECK(table.observe(r1, "192.168.1.43", 5000));
    CHECK_EQ(table.entries().size(), size_t{1});
    CHECK(table.entries()[0].pairing_open);
    CHECK_EQ(table.entries()[0].tcp_port, uint16_t{47999});
    CHECK_EQ(table.entries()[0].host, std::string("192.168.1.43"));

    // Second TV seen at t=2000; invalid messages rejected.
    DiscoverReplyMessage r2 = r1;
    r2.tv_id = "8877665544332211";
    r2.label = "Bedroom TV";
    CHECK(table.observe(r2, "192.168.1.50", 2000));
    CHECK_EQ(table.entries().size(), size_t{2});

    DiscoverReplyMessage bad_r = r2;
    bad_r.tcp_port = 0;
    CHECK(!table.observe(bad_r, "192.168.1.50", 2000));
    CHECK(!table.observe(r2, "not-an-ip", 2000));

    // At t=16999 (14999ms after r2), both still alive; at t=17000 (15000ms after r2), r2 pruned!
    table.prune(16999);
    CHECK_EQ(table.entries().size(), size_t{2});
    table.prune(17000);
    CHECK_EQ(table.entries().size(), size_t{1});
    CHECK_EQ(table.entries()[0].tv_id, std::string("1122334455667788"));
    table.prune(20000);
    CHECK(table.entries().empty());

    // Multi-byte UTF-8 clamping never splits a UTF-8 codepoint at byte 32.
    {
        std::string utf8_label;
        for (int i = 0; i < 15; ++i) utf8_label += "\xc3\xa9";  // 15 * 2 = 30 bytes
        utf8_label += "\xe2\x82\xac";                            // +3 bytes = 33 bytes -> must drop whole 3-byte char!
        const std::string clamped = sanitize_label(utf8_label, "TV");
        CHECK_EQ(clamped.size(), size_t{30});
    }

    // Discovery table cap (kMaxDiscoveredTvs = 16): 17th evicts oldest last_seen_ms.
    for (size_t i = 0; i < kMaxDiscoveredTvs + 1; ++i) {
        DiscoverReplyMessage r;
        char id_buf[17];
        snprintf(id_buf, sizeof(id_buf), "bb000000000000%02zu", i);
        r.tv_id = id_buf;
        r.label = "TV";
        r.tcp_port = 47961;
        r.caps = caps::kController;
        CHECK(table.observe(r, "192.168.1.42", 1000 + static_cast<int64_t>(i)));
    }
    CHECK_EQ(table.entries().size(), kMaxDiscoveredTvs);
    bool has_evicted = false;
    for (const auto &e : table.entries()) {
        if (e.tv_id == "bb00000000000000") has_evicted = true;
    }
    CHECK(!has_evicted);
}

// 7. Storage limits/symlinks/corruption, OpenSSL X25519 low-order rejection, wire & redaction.
static void test_store_crypto_wire_and_redaction() {
    // OpenSSL RFC 7748 X25519 vector + low-order all-zero rejection.
    {
        std::array<uint8_t, kKeyBytes> alice_priv{};
        std::array<uint8_t, kKeyBytes> bob_pub{};
        std::array<uint8_t, kKeyBytes> expected{};
        CHECK(hex_to_bytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a",
                           alice_priv.data(), alice_priv.size()));
        CHECK(hex_to_bytes("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f",
                           bob_pub.data(), bob_pub.size()));
        CHECK(hex_to_bytes("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742",
                           expected.data(), expected.size()));
        std::array<uint8_t, kKeyBytes> shared{};
        CHECK(openssl_x25519_derive(alice_priv, bob_pub, shared));
        CHECK(openssl_constant_time_eq(shared.data(), expected.data(), expected.size()));

        // Canonical Curve25519 low-order points MUST be rejected!
        const char *low_order_hex[] = {
            "0000000000000000000000000000000000000000000000000000000000000000",
            "0100000000000000000000000000000000000000000000000000000000000000",
            "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800",
            "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157",
            "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
            "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
            "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
        };
        for (const char *bad_hex : low_order_hex) {
            std::array<uint8_t, kKeyBytes> bad_pub{};
            CHECK(hex_to_bytes(bad_hex, bad_pub.data(), bad_pub.size()));
            std::array<uint8_t, kKeyBytes> out{};
            CHECK(!openssl_x25519_derive(alice_priv, bad_pub, out));
        }
    }

    // CompanionStore via real FileStorage: round-trip, 0600 perms, >32 KiB cap, O_NOFOLLOW symlink,
    // malformed JSON, and wipe.
    {
        const std::string dir = make_temp_dir("store");
        CHECK(!dir.empty());
        storage::FileStorage fs(dir);
        CompanionStore store(fs);

        CompanionStoreData data;
        data.local_id = "1122334455667788";
        data.peers.push_back(
            {"a1b2c3d4e5f60718", "My Phone", std::string(64, 'c'), 7, 1798573200});
        data.tvs.push_back({"8877665544332211", "Living Room TV", "192.168.1.42", 47961,
                            caps::kController, std::string(64, 'd'), 3, 1798573201});
        CHECK(store.save(data));

        const std::string path = dir + "/" + kCompanionStoreKey;
        struct stat st {};
        CHECK_EQ(::stat(path.c_str(), &st), 0);
        CHECK_EQ(static_cast<int>(st.st_mode & 0777), 0600);

        bool valid = false;
        CompanionStoreData loaded = store.load(&valid);
        CHECK(valid);
        CHECK_EQ(loaded.local_id, data.local_id);
        CHECK_EQ(loaded.peers.size(), size_t{1});
        CHECK_EQ(loaded.peers[0].last_seq, uint64_t{7});
        CHECK_EQ(loaded.tvs.size(), size_t{1});
        CHECK_EQ(loaded.tvs[0].next_seq, uint64_t{3});

        // Oversized (> 32 KiB) file rejected pre-read by FileStorage::load_bounded & CompanionStore.
        {
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            ofs << "{\"version\":1,\"pad\":\"" << std::string(kMaxStoreBytes + 256, 'x') << "\"}";
        }
        auto bounded_res = fs.load_bounded(kCompanionStoreKey, kMaxStoreBytes);
        CHECK(!bounded_res.ok());
        CHECK_EQ(bounded_res.error().code, std::string("storage.too_large"));
        valid = true;
        auto big = store.load(&valid);
        CHECK(!valid);
        CHECK(big.peers.empty());
        valid = true;
        auto big_direct = CompanionStore::load_from_file(path, &valid);
        CHECK(!valid);
        CHECK(big_direct.peers.empty());

        // Oversized regular file (> 4 MiB) rejected pre-read by FileStorage::load() itself.
        {
            const std::string huge_path = dir + "/huge.bin";
            std::ofstream ofs(huge_path, std::ios::binary | std::ios::trunc);
            std::string chunk(65536, 'Z');
            for (size_t written = 0; written < storage::FileStorage::kMaxFileBytes + 1024u;
                 written += chunk.size()) {
                ofs.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
            }
            ofs.close();
            auto huge_res = fs.load("huge.bin");
            CHECK(!huge_res.ok());
            CHECK_EQ(huge_res.error().code, std::string("storage.too_large"));
            ::unlink(huge_path.c_str());
        }

        // Unsigned JSON integer wrap (18446744073709551615) rejected in store version and tcp_port.
        {
            bool wrap_valid = true;
            (void)parse_companion_store_text(
                "{\"version\":18446744073709551615,\"local_id\":\"1122334455667788\"}",
                &wrap_valid);
            CHECK(!wrap_valid);

            bool port_wrap_valid = false;
            auto parsed = parse_companion_store_text(
                std::string("{\"version\":1,\"local_id\":\"1122334455667788\",\"tvs\":[{\"tv_id\":") +
                    "\"8877665544332211\",\"last_host\":\"192.168.1.42\",\"tcp_port\":" +
                    "18446744073709551615,\"shared_secret_hex\":\"" + std::string(64, 'a') +
                    "\"}]}",
                &port_wrap_valid);
            CHECK(port_wrap_valid);
            CHECK(parsed.tvs.empty());
        }

        // Malformed JSON rejected cleanly without crashing.
        {
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            ofs << "{not-json";
        }
        valid = true;
        (void)store.load(&valid);
        CHECK(!valid);

        // Symlink MUST be rejected via O_NOFOLLOW (both through FileStorage and load_from_file).
        const std::string target_path = dir + "/real.json";
        {
            std::ofstream ofs(target_path, std::ios::binary | std::ios::trunc);
            ofs << serialize_companion_store_text(data);
        }
        ::unlink(path.c_str());
        CHECK_EQ(::symlink(target_path.c_str(), path.c_str()), 0);
        valid = true;
        auto sym_via_fs = store.load(&valid);
        CHECK(!valid);
        CHECK(sym_via_fs.peers.empty());
        valid = true;
        auto sym_direct = CompanionStore::load_from_file(path, &valid);
        CHECK(!valid);
        CHECK(sym_direct.peers.empty());

        CHECK(store.wipe());
        CHECK(::lstat(path.c_str(), &st) != 0);
        remove_tree_simple(dir, {"real.json", kCompanionStoreKey});
    }

    // Wire framing & bounds.
    {
        std::string buf = "hello\nworld\r\n";
        std::string line;
        CHECK(take_ndjson_line(buf, kMaxTcpFrameBytes, line) == LineStatus::Line);
        CHECK_EQ(line, std::string("hello"));
        CHECK(take_ndjson_line(buf, kMaxTcpFrameBytes, line) == LineStatus::Line);
        CHECK_EQ(line, std::string("world"));
        CHECK(buf.empty());

        std::string with_nul("{\"v\":1}", 7);
        with_nul.push_back('\0');
        with_nul += "\n";
        CHECK(take_ndjson_line(with_nul, kMaxTcpFrameBytes, line) == LineStatus::InvalidChars);

        std::string huge(kMaxTcpFrameBytes + 10, 'x');
        CHECK(take_ndjson_line(huge, kMaxTcpFrameBytes, line) == LineStatus::TooLarge);

        DecodedMessage msg;
        CHECK(!decode_udp_message(std::string(kMaxUdpDatagramBytes + 1, 'a'), msg));
        CHECK(!decode_tcp_message("{\"v\":2,\"type\":\"discover\"}", msg));

        // Signed int overflow / unsigned JSON wrap regression tests (UBSan-verified).
        CHECK(decode_tcp_message(
            "{\"v\":1,\"type\":\"error\",\"code\":\"locked_out\",\"detail\":\"rate\","
            "\"retry_after_s\":2147483647}",
            msg));
        CHECK(msg.type == MessageType::Error);
        CHECK_EQ(msg.error_reply.retry_after_s, 3600);
        CHECK(!decode_tcp_message(
            "{\"v\":1,\"type\":\"error\",\"code\":\"locked_out\",\"retry_after_s\":-1}", msg));
        CHECK(!decode_tcp_message(
            "{\"v\":1,\"type\":\"error\",\"code\":\"locked_out\","
            "\"retry_after_s\":18446744073709551615}",
            msg));

        // Ack reply round-trip + backwards-compatible legacy cast_reply decode as Ack.
        AckReply ack{StatusCode::Ok, "unbound"};
        CHECK(decode_tcp_message(encode_ack_reply(ack), msg));
        CHECK(msg.type == MessageType::Ack);
        CHECK(msg.ack_reply.code == StatusCode::Ok);
        CHECK_EQ(msg.ack_reply.detail, std::string("unbound"));
        CHECK(decode_tcp_message("{\"v\":1,\"type\":\"cast_reply\",\"code\":\"ok\",\"detail\":\"unpaired\"}",
                                 msg));
        CHECK(msg.type == MessageType::Ack);
        CHECK(msg.ack_reply.code == StatusCode::Ok);
        CHECK_EQ(msg.ack_reply.detail, std::string("unpaired"));

        // Legacy cast_prepare / cast_launch / cast_stop decode cleanly as legacy_unsupported so
        // the receiver replies StatusCode::Unsupported instead of invalid_message.
        for (const char *legacy_type : {"cast_prepare", "cast_launch", "cast_stop"}) {
            DecodedMessage legacy_msg;
            const std::string raw = std::string("{\"v\":1,\"type\":\"") + legacy_type +
                                    "\",\"device_id\":\"a1b2c3d4e5f60718\"}";
            CHECK(decode_tcp_message(raw, legacy_msg));
            CHECK(legacy_msg.legacy_unsupported);
        }

        CHECK(!decode_udp_message(
            "{\"v\":1,\"type\":\"discover_reply\",\"tv_id\":\"1122334455667788\","
            "\"label\":\"TV\",\"tcp_port\":18446744073709551615,\"caps\":2,"
            "\"pairing_open\":false}",
            msg));

        // Deep JSON nesting stack-overflow guard (> 8 levels rejected pre-parse; braces inside
        // string literals are ignored).
        std::string deep_nested = std::string(1000, '[') + std::string(1000, ']');
        CHECK(!decode_tcp_message(deep_nested, msg));
        CHECK(!decode_udp_message(std::string(200, '{') + std::string(200, '}'), msg));
        CHECK(decode_tcp_message(
            "{\"v\":1,\"type\":\"error\",\"code\":\"busy\",\"detail\":\"{{{{{{{{{{{{\"}", msg));
        CHECK(msg.type == MessageType::Error);
    }

    // LAN enumeration fallback & broadcast targets.
    {
        const auto ioctl_ifaces = enumerate_lan_ipv4_via_ioctl();
        for (const auto &iface : ioctl_ifaces) {
            CHECK(is_valid_ipv4(iface.ipv4));
            CHECK(iface.ipv4.rfind("127.", 0) != 0);
        }
        const auto targets = discovery_broadcast_targets();
        CHECK(!targets.empty());
        CHECK_EQ(targets[0], std::string("255.255.255.255"));
    }

    // Diagnostics redaction for companion secrets & openxcloud-cast:// query strings.
    {
        using application::redact_secrets;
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
        CHECK_EQ(redact_secrets("pk_p=abcdef012345"), std::string("pk_p=[redacted]"));
        CHECK_EQ(redact_secrets("pk_t=fedcba543210"), std::string("pk_t=[redacted]"));
        CHECK_EQ(redact_secrets("pair openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&pin=482917&fp=deadbeef01234567 now"),
                 std::string("pair openxcloud-cast://v1?[redacted] now"));
        const std::string redacted_ip = redact_secrets("cast target 192.168.1.42:47961");
        CHECK(redacted_ip.find("192.168.1.42") == std::string::npos);
        CHECK(redacted_ip.find("[redacted-ip]") != std::string::npos);
    }
}

// 7. Zero-friction 1-click TV approval handshake: X25519 match code, delayed pair_key derivation,
//    HMAC proof verification, 10s grace window, anti-spam cooldown/pair_busy/tv_busy, expiry, cancel.
static void test_approval_handshake_crypto_and_antispam() {
    const CryptoOps crypto = openssl_crypto_ops();
    const std::string tv_id = "1122334455667788";
    const std::string peer1_id = "a1b2c3d4e5f60718";
    const std::string peer2_id = "f1e2d3c4b5a69788";
    const int64_t t0 = 50000;
    const int64_t unix_s = 1798573260;

    // Sanitization: control chars stripped, UTF-8 safely clamped <= 48 bytes (incl. multi-byte
    // character straddling byte 48 without leaving a truncated UTF-8 sequence).
    {
        const std::string dirty = "Pixel\x07 9\n Pro " + std::string(60, 'x');
        const std::string clean = sanitize_approval_device_name(dirty, "Phone");
        CHECK(clean.size() <= kMaxApprovalDeviceNameBytes);
        CHECK(!has_control_or_nul(clean));
        CHECK(clean.find("Pixel 9 Pro") == 0);
        CHECK_EQ(sanitize_approval_device_name("\x01\x02   ", "Phone"), std::string("Phone"));

        // 47 ASCII 'a' + 2-byte UTF-8 'é' (0xC3 0xA9) = 49 bytes -> must clamp cleanly to 47 bytes.
        const std::string straddle2 = std::string(47, 'a') + "\xC3\xA9";
        const std::string clamped2 = sanitize_approval_device_name(straddle2, "Phone");
        CHECK_EQ(clamped2.size(), size_t{47});
        CHECK_EQ(clamped2, std::string(47, 'a'));

        // 45 ASCII 'b' + 4-byte emoji (0xF0 0x9F 0x93 0xB1) = 49 bytes -> must clamp to 45 bytes.
        const std::string straddle4 = std::string(45, 'b') + "\xF0\x9F\x93\xB1";
        const std::string clamped4 = sanitize_approval_device_name(straddle4, "Phone");
        CHECK_EQ(clamped4.size(), size_t{45});
        CHECK_EQ(clamped4, std::string(45, 'b'));
    }

    // Low-order / all-zero X25519 pk_p and pk_t MUST be rejected on both TV and Phone sides.
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};

        const std::string zero_pk(64, '0');
        // RFC 7748 low-order point: 1 followed by 31 zero bytes.
        const std::string low_order_pk = "01" + std::string(62, '0');

        PairApprovalRequestMessage bad_req;
        bad_req.version = kProtocolVersion;
        bad_req.peer_id = peer1_id;
        bad_req.device_name = "Bad Key";
        bad_req.request_id = "0123456789abcdef0123456789abcdef";

        bad_req.pk_p = zero_pk;
        CHECK(rx.handle_approval_request(crypto, t0, bad_req, "192.168.1.60", ready).status ==
              StatusCode::AuthFailed);
        bad_req.pk_p = low_order_pk;
        CHECK(rx.handle_approval_request(crypto, t0, bad_req, "192.168.1.60", ready).status ==
              StatusCode::AuthFailed);
        CHECK(!rx.pending_approval_info(t0).active);

        KeyPair phone_kp{};
        CHECK(crypto.generate_x25519(phone_kp));
        std::string code;
        std::array<uint8_t, kKeyBytes> key{};
        CHECK(!compute_approval_client_session(crypto, phone_kp, tv_id, peer1_id,
                                               bad_req.request_id, zero_pk, code, key));
        CHECK(!compute_approval_client_session(crypto, phone_kp, tv_id, peer1_id,
                                               bad_req.request_id, low_order_pk, code, key));
    }

    // Cooldown table cap eviction (> 32 distinct peers/IPs): bounded at 32 entries, evicts oldest
    // while keeping newest entries enforced.
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};
        KeyPair kp{};

        // Generate 20 distinct declined peers+IPs (= 40 cooldown keys > 32 cap).
        std::vector<std::string> ids;
        std::vector<std::string> ips;
        for (int i = 0; i < 20; ++i) {
            char id_buf[24];
            std::snprintf(id_buf, sizeof(id_buf), "%016x", 0x1000 + i);
            char ip_buf[24];
            std::snprintf(ip_buf, sizeof(ip_buf), "192.168.9.%d", 10 + i);
            ids.push_back(id_buf);
            ips.push_back(ip_buf);

            PairApprovalRequestMessage req;
            CHECK(build_approval_pair_request(crypto, id_buf, "Phone", kp, req));
            const int64_t ts = t0 + i * 100;
            CHECK(rx.handle_approval_request(crypto, ts, req, ip_buf, ready).status ==
                  StatusCode::Ok);
            CHECK(rx.decline_pending_approval(crypto, req.request_id, ts + 10));
        }

        // Most recent peer MUST still be in cooldown.
        {
            PairApprovalRequestMessage req;
            CHECK(build_approval_pair_request(crypto, ids.back(), "Phone", kp, req));
            CHECK(rx.handle_approval_request(crypto, t0 + 2500, req, ips.back(), ready).status ==
                  StatusCode::Cooldown);
        }
        // Oldest peer/IP was evicted once > 32 entries accumulated, so it is no longer blocked.
        {
            PairApprovalRequestMessage req;
            CHECK(build_approval_pair_request(crypto, ids.front(), "Phone", kp, req));
            CHECK(rx.handle_approval_request(crypto, t0 + 2500, req, ips.front(), ready).status ==
                  StatusCode::Ok);
        }
    }

    // pair_cancel spam loop triggers 30s cooldown on 2nd cancel within 60s (per peer_id and IP).
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};
        KeyPair kp{};

        // 1st request + cancel: allowed (legitimate accidental tap).
        PairApprovalRequestMessage r1;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Phone", kp, r1));
        CHECK(rx.handle_approval_request(crypto, t0, r1, "192.168.1.91", ready).status ==
              StatusCode::Ok);
        std::string cid;
        CHECK(rx.handle_approval_cancel(crypto, t0 + 200,
                                        {kProtocolVersion, r1.request_id, peer1_id}, cid));

        // 2nd request + cancel within 60s (even with rotated peer_id from same IP!): arms 30s cooldown!
        PairApprovalRequestMessage r2;
        CHECK(build_approval_pair_request(crypto, peer2_id, "Phone", kp, r2));
        CHECK(rx.handle_approval_request(crypto, t0 + 400, r2, "192.168.1.91", ready).status ==
              StatusCode::Ok);
        CHECK(rx.handle_approval_cancel(crypto, t0 + 600,
                                        {kProtocolVersion, r2.request_id, peer2_id}, cid));

        // 3rd immediate attempt from same IP -> Cooldown!
        PairApprovalRequestMessage r3;
        CHECK(build_approval_pair_request(crypto, "aaaaaaaaaaaaaaaa", "Spammer", kp, r3));
        auto cd = rx.handle_approval_request(crypto, t0 + 800, r3, "192.168.1.91", ready);
        CHECK(cd.status == StatusCode::Cooldown);
        CHECK(cd.retry_after_s >= 29);

        // After 30s cooldown elapses, request succeeds again.
        CHECK(rx.handle_approval_request(crypto, t0 + 600 + kApprovalCooldownMs, r3,
                                         "192.168.1.91", ready)
                  .status == StatusCode::Ok);
    }

    // Wire round-trip & disambiguation between PIN pair_request and Approval pair_request.
    {
        KeyPair kp{};
        PairApprovalRequestMessage req;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Pixel 9", kp, req));
        CHECK(is_valid_request_id(req.request_id));
        const std::string wire = encode_pair_approval_request(req);
        CHECK(wire.find("\"type\":\"pair_request\"") != std::string::npos);
        CHECK(wire.find("\"request_id\"") != std::string::npos);
        DecodedMessage dec;
        CHECK(decode_tcp_message(wire, dec));
        CHECK(dec.type == MessageType::PairApprovalRequest);
        CHECK_EQ(dec.pair_approval_request.peer_id, peer1_id);
        CHECK_EQ(dec.pair_approval_request.device_name, std::string("Pixel 9"));
        CHECK_EQ(dec.pair_approval_request.request_id, req.request_id);

        // Mixing PIN nonce_p + request_id MUST be rejected.
        const std::string mixed =
            "{\"v\":1,\"type\":\"pair_request\",\"peer_id\":\"" + peer1_id +
            "\",\"device_name\":\"Bad\",\"pk_p\":\"" + req.pk_p +
            "\",\"request_id\":\"" + req.request_id +
            "\",\"nonce_p\":\"0123456789abcdef0123456789abcdef\"}";
        DecodedMessage bad;
        CHECK(!decode_tcp_message(mixed, bad));

        // PairStatus / PairCancel / PairStatusReply round-trips.
        PairStatusMessage st_msg{kProtocolVersion, req.request_id, peer1_id};
        CHECK(decode_tcp_message(encode_pair_status(st_msg), dec));
        CHECK(dec.type == MessageType::PairStatus);
        CHECK_EQ(dec.pair_status.request_id, req.request_id);

        PairCancelMessage cancel_msg{kProtocolVersion, req.request_id, peer1_id};
        CHECK(decode_tcp_message(encode_pair_cancel(cancel_msg), dec));
        CHECK(dec.type == MessageType::PairCancel);
        CHECK_EQ(dec.pair_cancel.peer_id, peer1_id);

        PairStatusReplyMessage pend_reply;
        pend_reply.status = ApprovalStatus::Pending;
        pend_reply.tv_id = tv_id;
        pend_reply.label = "Living Room TV";
        pend_reply.pk_t = req.pk_p;
        pend_reply.request_id = req.request_id;
        pend_reply.expires_in_s = 28;
        CHECK(decode_tcp_message(encode_pair_status_reply(pend_reply), dec));
        CHECK(dec.type == MessageType::PairStatusReply);
        CHECK(dec.pair_status_reply.status == ApprovalStatus::Pending);
        CHECK_EQ(dec.pair_status_reply.expires_in_s, 28);
    }

    // Eligibility rejections: disabled, not signed in, tv_busy (streaming / PiP).
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        KeyPair kp{};
        PairApprovalRequestMessage req;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Pixel 9", kp, req));

        ApprovalEligibility disabled{false, true, false};
        CHECK(rx.handle_approval_request(crypto, t0, req, "192.168.1.50", disabled).status ==
              StatusCode::Disabled);

        ApprovalEligibility signed_out{true, false, false};
        CHECK(rx.handle_approval_request(crypto, t0, req, "192.168.1.50", signed_out).status ==
              StatusCode::NotSignedIn);

        ApprovalEligibility streaming{true, true, true};
        CHECK(rx.handle_approval_request(crypto, t0, req, "192.168.1.50", streaming).status ==
              StatusCode::TvBusy);
        CHECK(!rx.pending_approval_info(t0).active);
    }

    // Happy path: identical 4-digit code + 32B pair_key, proof verification, wrong proof rejected,
    //             10s approved grace window, wrong peer cannot read proof.
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};

        KeyPair phone_kp{};
        PairApprovalRequestMessage req;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Pixel 9", phone_kp, req));

        auto init = rx.handle_approval_request(crypto, t0, req, "192.168.1.50", ready);
        CHECK(init.status == StatusCode::Ok);
        CHECK(init.reply.status == ApprovalStatus::Pending);
        CHECK(init.prompt.active);
        CHECK(is_valid_match_code(init.prompt.match_code));
        CHECK(rx.paired_peers().empty());  // Must NOT persist before explicit Allow!

        // Phone derives match code + pair_key independently.
        std::string phone_code;
        std::array<uint8_t, kKeyBytes> phone_pair_key{};
        CHECK(compute_approval_client_session(crypto, phone_kp, init.reply.tv_id, peer1_id,
                                              req.request_id, init.reply.pk_t, phone_code,
                                              phone_pair_key));
        CHECK_EQ(phone_code, init.prompt.match_code);

        // Concurrent 2nd peer MUST be rejected with PairBusy.
        KeyPair kp2{};
        PairApprovalRequestMessage req2;
        CHECK(build_approval_pair_request(crypto, peer2_id, "Galaxy S24", kp2, req2));
        CHECK(rx.handle_approval_request(crypto, t0 + 500, req2, "192.168.1.51", ready).status ==
              StatusCode::PairBusy);

        // Status poll before Allow returns pending with updated remaining seconds.
        auto st_pend = rx.handle_approval_status(crypto, t0 + 3000, {kProtocolVersion, req.request_id, peer1_id});
        CHECK(st_pend.status == StatusCode::Ok);
        CHECK(st_pend.reply.status == ApprovalStatus::Pending);
        CHECK_EQ(st_pend.reply.expires_in_s, 27);

        // Explicit TV Allow derives pair_key & proof and persists peer.
        auto dec = rx.approve_pending_approval(crypto, req.request_id, t0 + 4000, unix_s);
        CHECK(dec.ok);
        CHECK(dec.store_dirty);
        CHECK(!rx.pending_approval_info(t0 + 4000).active);
        CHECK_EQ(rx.paired_peers().size(), size_t{1});

        // Poll returns approved + valid HMAC proof tag; retried poll within 10s also succeeds!
        auto st_app = rx.handle_approval_status(crypto, t0 + 4500, {kProtocolVersion, req.request_id, peer1_id});
        CHECK(st_app.status == StatusCode::Ok);
        CHECK(st_app.reply.status == ApprovalStatus::Approved);
        CHECK(is_valid_key_hex(st_app.reply.tv_proof));

        // Different peer_id MUST NOT receive the proof tag.
        auto st_wrong_peer = rx.handle_approval_status(crypto, t0 + 4600, {kProtocolVersion, req.request_id, peer2_id});
        CHECK(st_wrong_peer.reply.status == ApprovalStatus::Expired);
        CHECK(st_wrong_peer.reply.tv_proof.empty());

        // Tampered proof tag MUST fail verification.
        std::string bad_proof = st_app.reply.tv_proof;
        bad_proof[0] = (bad_proof[0] == '0') ? '1' : '0';
        std::string bad_secret;
        CHECK(!verify_approval_server_proof(crypto, phone_pair_key, tv_id, peer1_id, req.request_id,
                                            init.reply.pk_t, req.pk_p, bad_proof, bad_secret));
        CHECK(bad_secret.empty());

        // Valid proof verifies and yields exact same 32B shared secret as TV stored.
        std::string phone_secret_hex;
        CHECK(verify_approval_server_proof(crypto, phone_pair_key, tv_id, peer1_id, req.request_id,
                                           init.reply.pk_t, req.pk_p, st_app.reply.tv_proof,
                                           phone_secret_hex));
        CHECK_EQ(phone_secret_hex, rx.paired_peers()[0].shared_secret_hex);

        // Retry within 10s grace succeeds; after 10s grace returns expired.
        auto st_retry = rx.handle_approval_status(crypto, t0 + 9000, {kProtocolVersion, req.request_id, peer1_id});
        CHECK(st_retry.reply.status == ApprovalStatus::Approved);
        CHECK_EQ(st_retry.reply.tv_proof, st_app.reply.tv_proof);

        auto st_late = rx.handle_approval_status(
            crypto, t0 + 4000 + kApprovalGraceMs, {kProtocolVersion, req.request_id, peer1_id});
        CHECK(st_late.reply.status == ApprovalStatus::Expired);

        // Signed ControllerBind using derived pair_key verifies on TV!
        AuthEnvelope bind_cmd;
        bind_cmd.version = kProtocolVersion;
        bind_cmd.type = MessageType::ControllerBind;
        bind_cmd.device_id = peer1_id;
        bind_cmd.ts = unix_s + 5;
        bind_cmd.seq = 1;
        bind_cmd.nonce = "0123456789abcdef0123456789abcdef";
        CHECK(sign_envelope(crypto, phone_secret_hex, bind_cmd));
        CHECK(rx.verify_command(crypto, unix_s + 5, bind_cmd).status == StatusCode::Ok);
    }

    // Decline arms 30s cooldown on BOTH peer_id and peer_ip.
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};

        KeyPair kp{};
        PairApprovalRequestMessage req;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Spam Phone", kp, req));
        CHECK(rx.handle_approval_request(crypto, t0, req, "192.168.1.99", ready).status ==
              StatusCode::Ok);
        CHECK(rx.decline_pending_approval(crypto, req.request_id, t0 + 1000));
        CHECK(rx.paired_peers().empty());

        auto st = rx.handle_approval_status(crypto, t0 + 1200, {kProtocolVersion, req.request_id, peer1_id});
        CHECK(st.reply.status == ApprovalStatus::Declined);

        // Same peer_id from new IP -> Cooldown!
        PairApprovalRequestMessage req_same_id;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Spam Phone", kp, req_same_id));
        auto cd1 = rx.handle_approval_request(crypto, t0 + 2000, req_same_id, "192.168.1.100", ready);
        CHECK(cd1.status == StatusCode::Cooldown);
        CHECK(cd1.retry_after_s >= 28);

        // New peer_id from same IP -> Cooldown!
        PairApprovalRequestMessage req_same_ip;
        CHECK(build_approval_pair_request(crypto, peer2_id, "Rotated ID", kp, req_same_ip));
        auto cd2 = rx.handle_approval_request(crypto, t0 + 2000, req_same_ip, "192.168.1.99", ready);
        CHECK(cd2.status == StatusCode::Cooldown);

        // After 30s cooldown expires, retry is accepted cleanly.
        auto after_cd = rx.handle_approval_request(
            crypto, t0 + 1000 + kApprovalCooldownMs, req_same_id, "192.168.1.99", ready);
        CHECK(after_cd.status == StatusCode::Ok);
    }

    // 30s TTL expiry auto-declines and arms 30s cooldown.
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};

        KeyPair kp{};
        PairApprovalRequestMessage req;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Phone", kp, req));
        CHECK(rx.handle_approval_request(crypto, t0, req, "192.168.1.77", ready).status ==
              StatusCode::Ok);

        const std::string expired_id = rx.tick(crypto, t0 + kApprovalPromptTtlMs);
        CHECK_EQ(expired_id, req.request_id);
        CHECK(!rx.pending_approval_info(t0 + kApprovalPromptTtlMs).active);

        auto st = rx.handle_approval_status(
            crypto, t0 + kApprovalPromptTtlMs + 500, {kProtocolVersion, req.request_id, peer1_id});
        CHECK(st.reply.status == ApprovalStatus::Expired);

        // Cooldown is active after timeout!
        PairApprovalRequestMessage req2;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Phone", kp, req2));
        CHECK(rx.handle_approval_request(
                  crypto, t0 + kApprovalPromptTtlMs + 1000, req2, "192.168.1.77", ready)
                  .status == StatusCode::Cooldown);
    }

    // Phone pair_cancel dismisses prompt cleanly (wrong peer ignored) & wipe_all cancels prompt.
    {
        CompanionReceiverState rx;
        rx.configure(tv_id, "Living Room TV", caps::kController);
        ApprovalEligibility ready{true, true, false};

        KeyPair kp{};
        PairApprovalRequestMessage req;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Phone", kp, req));
        CHECK(rx.handle_approval_request(crypto, t0, req, "192.168.1.88", ready).status ==
              StatusCode::Ok);

        std::string cancelled_id;
        CHECK(!rx.handle_approval_cancel(crypto, t0 + 500,
                                         {kProtocolVersion, req.request_id, peer2_id}, cancelled_id));
        CHECK(rx.pending_approval_info(t0 + 500).active);

        CHECK(rx.handle_approval_cancel(crypto, t0 + 600,
                                        {kProtocolVersion, req.request_id, peer1_id}, cancelled_id));
        CHECK_EQ(cancelled_id, req.request_id);
        CHECK(!rx.pending_approval_info(t0 + 600).active);
        CHECK(rx.handle_approval_status(crypto, t0 + 700,
                                        {kProtocolVersion, req.request_id, peer1_id})
                  .reply.status == ApprovalStatus::Cancelled);

        // Sign-out wipe cancels active prompt and wipes peers.
        PairApprovalRequestMessage req2;
        CHECK(build_approval_pair_request(crypto, peer1_id, "Phone", kp, req2));
        CHECK(rx.handle_approval_request(crypto, t0 + 800, req2, "192.168.1.88", ready).status ==
              StatusCode::Ok);
        CHECK(rx.pending_approval_info(t0 + 800).active);
        rx.wipe_all(crypto, "fedcba9876543210");
        CHECK(!rx.pending_approval_info(t0 + 800).active);
    }
}

// 10. Wireless Phone Controller binary "OXCI" codec, key derivation, verify-before-update,
//     wrap-safe seq, deadman/auto-unbind timers, and bind conflict/rotation rules.
static void test_wireless_controller_oxci_codec_and_bind_state() {
    const CryptoOps crypto = openssl_crypto_ops();
    const std::string tv_id = "1122334455667788";
    const std::string dev1 = "a1b2c3d4e5f60718";
    const std::string dev2 = "81706f5e4d3c2b1a";
    const std::string secret1(64, 'a');
    const std::string secret2(64, 'b');
    const std::string nonce1 = "0102030405060708090a0b0c0d0e0f10";
    const std::string nonce2 = "100f0e0d0c0b0a090807060504030201";

    // Canonical payloads & TCP JSON codecs for controller_bind / controller_unbind / reply.
    {
        AuthEnvelope bind_env;
        bind_env.type = MessageType::ControllerBind;
        bind_env.device_id = dev1;
        bind_env.ts = 1798573260;
        bind_env.seq = 1;
        bind_env.nonce = nonce1;
        CHECK_EQ(canonical_payload(bind_env), std::string(""));
        CHECK(sign_envelope(crypto, secret1, bind_env));
        DecodedMessage dec;
        CHECK(decode_tcp_message(encode_auth_envelope(bind_env), dec));
        CHECK(dec.type == MessageType::ControllerBind);
        CHECK(verify_envelope_hmac(crypto, secret1, dec.auth_envelope));

        AuthEnvelope unbind_env = bind_env;
        unbind_env.type = MessageType::ControllerUnbind;
        unbind_env.seq = 2;
        unbind_env.bind_id = 0xDEADBEEFu;
        CHECK_EQ(canonical_payload(unbind_env), std::string("3735928559"));
        CHECK(sign_envelope(crypto, secret1, unbind_env));
        CHECK(decode_tcp_message(encode_auth_envelope(unbind_env), dec));
        CHECK(dec.type == MessageType::ControllerUnbind);
        CHECK_EQ(dec.auth_envelope.bind_id, 0xDEADBEEFu);
        CHECK(verify_envelope_hmac(crypto, secret1, dec.auth_envelope));

        // Tampering bind_id invalidates HMAC.
        dec.auth_envelope.bind_id = 0xDEADBEF0u;
        CHECK(!verify_envelope_hmac(crypto, secret1, dec.auth_envelope));

        ControllerBindReply reply;
        reply.code = StatusCode::Ok;
        reply.detail = "bound";
        reply.bind_id = 0x12345678u;
        reply.bind_nonce = nonce1;
        reply.udp_port = 47961;
        reply.deadman_ms = 500;
        reply.keepalive_ms = 150;
        reply.tv_label = "OpenXCloud TV (webOS)";
        reply.rumble_supported = false;
        CHECK(decode_tcp_message(encode_controller_bind_reply(reply), dec));
        CHECK(dec.type == MessageType::ControllerBindReply);
        CHECK_EQ(dec.controller_bind_reply.bind_id, 0x12345678u);
        CHECK_EQ(dec.controller_bind_reply.bind_nonce, nonce1);
        CHECK_EQ(dec.controller_bind_reply.udp_port, uint16_t{47961});
        CHECK_EQ(dec.controller_bind_reply.deadman_ms, 500);
        CHECK_EQ(dec.controller_bind_reply.keepalive_ms, 150);
        CHECK(!dec.controller_bind_reply.rumble_supported);
    }

    // Domain-separated key derivation depends on every parameter.
    std::array<uint8_t, kKeyBytes> key1{}, key_other_nonce{}, key_other_id{}, key_other_dev{};
    CHECK(derive_controller_input_key(crypto, secret1, tv_id, dev1, 42u, nonce1, key1));
    CHECK(derive_controller_input_key(crypto, secret1, tv_id, dev1, 42u, nonce2, key_other_nonce));
    CHECK(derive_controller_input_key(crypto, secret1, tv_id, dev1, 43u, nonce1, key_other_id));
    CHECK(derive_controller_input_key(crypto, secret1, tv_id, dev2, 42u, nonce1, key_other_dev));
    CHECK(key1 != key_other_nonce);
    CHECK(key1 != key_other_id);
    CHECK(key1 != key_other_dev);
    CHECK(!derive_controller_input_key(crypto, secret1, tv_id, dev1, 0u, nonce1, key_other_id));

    // "OXCI" 44-byte pack/unpack round-trip, bit-0 masking, trigger expansion, -32768 clamp,
    // and 1-bit tamper rejection on every byte.
    {
        ControllerInputPacket in;
        in.bind_id = 0x11223344u;
        in.seq = 7u;
        in.flags = kControllerFlagKeepalive;
        in.state.buttons = static_cast<uint16_t>(0x0001u | GamepadButton::kA | GamepadButton::kRS);
        in.state.lt = 257u * 128u;
        in.state.rt = 65535u;
        in.state.lx = -32768;  // must clamp to -32767
        in.state.ly = 32767;
        in.state.rx = -12345;
        in.state.ry = 23456;

        std::array<uint8_t, kControllerPacketBytes> wire{};
        CHECK(pack_controller_packet(crypto, key1, in, wire));
        CHECK(is_controller_udp_packet(wire.data(), wire.size()));
        CHECK_EQ(wire[0], static_cast<uint8_t>('O'));
        CHECK_EQ(wire[1], static_cast<uint8_t>('X'));
        CHECK_EQ(wire[2], static_cast<uint8_t>('C'));
        CHECK_EQ(wire[3], static_cast<uint8_t>('I'));
        CHECK_EQ(wire[4], kControllerWireVersion);
        CHECK_EQ(wire[5], kControllerFlagKeepalive);
        CHECK_EQ(wire[18], uint8_t{128});
        CHECK_EQ(wire[19], uint8_t{255});

        ControllerInputPacket out;
        CHECK(unpack_and_verify_controller_packet(crypto, key1, in.bind_id, wire.data(),
                                                  wire.size(), out));
        CHECK_EQ(out.bind_id, in.bind_id);
        CHECK_EQ(out.seq, in.seq);
        CHECK_EQ(out.flags, kControllerFlagKeepalive);
        CHECK_EQ(out.state.buttons, static_cast<uint16_t>(GamepadButton::kA | GamepadButton::kRS));
        CHECK_EQ(out.state.lt, uint16_t{32896});
        CHECK_EQ(out.state.rt, uint16_t{65535});
        CHECK_EQ(out.state.lx, int16_t{-32767});
        CHECK_EQ(out.state.ly, int16_t{32767});
        CHECK_EQ(out.state.rx, int16_t{-12345});
        CHECK_EQ(out.state.ry, int16_t{23456});

        // Raw wire with bit-0 set and -32768 stick + freshly signed MAC still masks/clamps on unpack.
        std::array<uint8_t, kControllerPacketBytes> raw = wire;
        raw[16] |= 0x01u;
        raw[20] = 0x00u;
        raw[21] = 0x80u;  // -32768 LE
        std::array<uint8_t, kKeyBytes> mac{};
        CHECK(crypto.hmac_sha256(key1.data(), key1.size(), raw.data(), 28u, mac));
        for (size_t i = 0; i < kControllerMacBytes; ++i) raw[28u + i] = mac[i];
        ControllerInputPacket raw_out;
        CHECK(unpack_and_verify_controller_packet(crypto, key1, in.bind_id, raw.data(), raw.size(),
                                                  raw_out));
        CHECK_EQ(static_cast<uint16_t>(raw_out.state.buttons & 0x0001u), uint16_t{0});
        CHECK_EQ(raw_out.state.lx, int16_t{-32767});

        // 1-bit flip on ANY byte 0..43 must be rejected.
        for (size_t pos = 0; pos < kControllerPacketBytes; ++pos) {
            auto tampered = wire;
            tampered[pos] ^= 0x01u;
            ControllerInputPacket bad;
            CHECK(!unpack_and_verify_controller_packet(crypto, key1, in.bind_id, tampered.data(),
                                                       tampered.size(), bad));
        }

        // Wrong length and wrong bind_id rejected.
        ControllerInputPacket bad;
        CHECK(!unpack_and_verify_controller_packet(crypto, key1, in.bind_id, wire.data(), 43u, bad));
        CHECK(!unpack_and_verify_controller_packet(crypto, key1, in.bind_id + 1u, wire.data(),
                                                   wire.size(), bad));
    }

    // CompanionControllerBindState: eligibility, verify-before-update, wrap-safe seq, deadman,
    // auto-unbind + key cleanse, same-device rotation, and other-device Busy rejection.
    {
        CompanionControllerBindState st;
        const int64_t t0 = 100000;

        // Eligibility failures.
        CHECK(st.bind(crypto, t0, tv_id, "TV", 47961, dev1, "Phone 1", secret1,
                      {false, true, true})
                  .status == StatusCode::Disabled);
        CHECK(st.bind(crypto, t0, tv_id, "TV", 47961, dev1, "Phone 1", secret1,
                      {true, false, true})
                  .status == StatusCode::NotSignedIn);
        CHECK(st.bind(crypto, t0, tv_id, "TV", 47961, dev1, "Phone 1", secret1,
                      {true, true, false})
                  .status == StatusCode::Busy);

        // Bind device 1.
        auto b1 = st.bind(crypto, t0, tv_id, "TV", 47961, dev1, "Phone 1", secret1,
                          {true, true, true});
        CHECK(b1.status == StatusCode::Ok);
        CHECK(b1.newly_connected);
        CHECK(st.active());

        std::array<uint8_t, kKeyBytes> phone_key{};
        CHECK(derive_controller_input_key(crypto, secret1, tv_id, dev1, b1.reply.bind_id,
                                          b1.reply.bind_nonce, phone_key));

        auto send_pkt = [&](uint32_t seq, uint16_t buttons, uint8_t flags, int64_t now_ms,
                            const std::array<uint8_t, kKeyBytes> &k, uint32_t bid,
                            bool corrupt_mac = false) {
            ControllerInputPacket p;
            p.bind_id = bid;
            p.seq = seq;
            p.flags = flags;
            p.state.buttons = buttons;
            std::array<uint8_t, kControllerPacketBytes> w{};
            CHECK(pack_controller_packet(crypto, k, p, w));
            if (corrupt_mac) w[43] ^= 0x80u;
            return st.handle_udp_packet(crypto, now_ms, w.data(), w.size());
        };

        // Valid seq=1 accepted.
        auto r1 = send_pkt(1u, GamepadButton::kA, 0u, t0 + 10, phone_key, b1.reply.bind_id);
        CHECK(r1.action == ControllerPacketAction::Input);
        CHECK_EQ(r1.state.buttons, GamepadButton::kA);
        CHECK_EQ(st.last_seq(), 1u);

        // Verify-before-update: spoofed huge seq with bad MAC MUST NOT advance last_seq!
        auto spoof =
            send_pkt(0x7FFFFFFFu, GamepadButton::kB, 0u, t0 + 20, phone_key, b1.reply.bind_id, true);
        CHECK(spoof.action == ControllerPacketAction::Drop);
        CHECK_EQ(st.last_seq(), 1u);

        // Legitimate seq=2 still accepted right after spoof attempt!
        auto r2 = send_pkt(2u, GamepadButton::kB, 0u, t0 + 30, phone_key, b1.reply.bind_id);
        CHECK(r2.action == ControllerPacketAction::Input);
        CHECK_EQ(r2.state.buttons, GamepadButton::kB);

        // Replay seq=2 and out-of-order seq=1 dropped.
        CHECK(send_pkt(2u, GamepadButton::kX, 0u, t0 + 35, phone_key, b1.reply.bind_id).action ==
              ControllerPacketAction::Drop);
        CHECK(send_pkt(1u, GamepadButton::kX, 0u, t0 + 36, phone_key, b1.reply.bind_id).action ==
              ControllerPacketAction::Drop);

        // Wrap-safe uint32_t seq across UINT32_MAX -> 0 -> 1.
        CHECK(send_pkt(0x7FFFFFFFu, GamepadButton::kX, 0u, t0 + 40, phone_key, b1.reply.bind_id)
                  .action == ControllerPacketAction::Input);
        CHECK(send_pkt(0xFFFFFFFEu, GamepadButton::kX, 0u, t0 + 45, phone_key, b1.reply.bind_id)
                  .action == ControllerPacketAction::Input);
        CHECK(send_pkt(0xFFFFFFFFu, GamepadButton::kX, 0u, t0 + 50, phone_key, b1.reply.bind_id)
                  .action == ControllerPacketAction::Input);
        CHECK(send_pkt(0u, GamepadButton::kY, 0u, t0 + 55, phone_key, b1.reply.bind_id).action ==
              ControllerPacketAction::Input);
        CHECK(send_pkt(1u, GamepadButton::kLB, 0u, t0 + 60, phone_key, b1.reply.bind_id).action ==
              ControllerPacketAction::Input);
        // Out-of-order behind wrap (UINT32_MAX when last_seq == 1) dropped!
        CHECK(send_pkt(0xFFFFFFFFu, GamepadButton::kRB, 0u, t0 + 65, phone_key, b1.reply.bind_id)
                  .action == ControllerPacketAction::Drop);

        // Other device rejected with Busy ("controller_in_use") while dev1 active.
        auto busy = st.bind(crypto, t0 + 70, tv_id, "TV", 47961, dev2, "Phone 2", secret2,
                            {true, true, true});
        CHECK(busy.status == StatusCode::Busy);
        CHECK_EQ(busy.reply.detail, std::string("controller_in_use"));
        CHECK_EQ(st.bind_id(), b1.reply.bind_id);

        // Same-device seamless rotation: new bind_id/key, last_seq reset, old bind_id rejected.
        auto b1_rot = st.bind(crypto, t0 + 80, tv_id, "TV", 47961, dev1, "Phone 1", secret1,
                              {true, true, true});
        CHECK(b1_rot.status == StatusCode::Ok);
        CHECK(!b1_rot.newly_connected);
        CHECK(b1_rot.reply.bind_id != b1.reply.bind_id);
        CHECK_EQ(st.last_seq(), 0u);
        CHECK(send_pkt(2u, GamepadButton::kA, 0u, t0 + 85, phone_key, b1.reply.bind_id).action ==
              ControllerPacketAction::Drop);

        std::array<uint8_t, kKeyBytes> phone_key2{};
        CHECK(derive_controller_input_key(crypto, secret1, tv_id, dev1, b1_rot.reply.bind_id,
                                          b1_rot.reply.bind_nonce, phone_key2));
        CHECK(send_pkt(1u, GamepadButton::kA, 0u, t0 + 100, phone_key2, b1_rot.reply.bind_id)
                  .action == ControllerPacketAction::Input);

        // 500 ms deadman neutralization & 5000 ms auto-unbind + key cleanse.
        CHECK(st.tick(crypto, t0 + 599).action == ControllerTickAction::None);
        CHECK(st.tick(crypto, t0 + 600).action == ControllerTickAction::DeadmanNeutralize);
        CHECK(st.active());
        CHECK(st.neutralized());
        CHECK(st.tick(crypto, t0 + 700).action == ControllerTickAction::None);

        auto auto_res = st.tick(crypto, t0 + 100 + kControllerAutoUnbindMs);
        CHECK(auto_res.action == ControllerTickAction::AutoUnbind);
        CHECK(!st.active());
        bool all_zero = true;
        for (uint8_t b : st.session_input_key()) {
            if (b != 0) all_zero = false;
        }
        CHECK(all_zero);

        // Fast UDP kFlagUnbind clears session and cleanses key.
        auto b2 = st.bind(crypto, t0 + 10000, tv_id, "TV", 47961, dev2, "Phone 2", secret2,
                          {true, true, true});
        CHECK(b2.status == StatusCode::Ok);
        std::array<uint8_t, kKeyBytes> key2{};
        CHECK(derive_controller_input_key(crypto, secret2, tv_id, dev2, b2.reply.bind_id,
                                          b2.reply.bind_nonce, key2));
        auto unb = send_pkt(1u, 0u, kControllerFlagUnbind, t0 + 10010, key2, b2.reply.bind_id);
        CHECK(unb.action == ControllerPacketAction::Unbind);
        CHECK(!st.active());
        for (uint8_t b : st.session_input_key()) CHECK_EQ(b, uint8_t{0});

        // Expired previous bind cleared during a rejected bind reports expired_previous + label.
        auto b3 = st.bind(crypto, t0 + 20000, tv_id, "TV", 47961, dev1, "Phone 1", secret1,
                          {true, true, true});
        CHECK(b3.status == StatusCode::Ok);
        auto b3_exp = st.bind(crypto, t0 + 20000 + kControllerAutoUnbindMs, tv_id, "TV", 47961,
                              dev2, "Phone 2", secret2, {true, false, true});
        CHECK(b3_exp.status == StatusCode::NotSignedIn);
        CHECK(b3_exp.expired_previous);
        CHECK_EQ(b3_exp.expired_device_label, std::string("Phone 1"));
        CHECK(!st.active());
        for (uint8_t b : st.session_input_key()) CHECK_EQ(b, uint8_t{0});
    }
}

int main() {
    test_canonical_signing_and_tamper();
    test_pairing_pin_lifecycle();
    test_bruteforce_lockout_and_rotation();
    test_replay_and_timestamp_protection();
    test_uri_and_discovery();
    test_store_crypto_wire_and_redaction();
    test_approval_handshake_crypto_and_antispam();
    test_wireless_controller_oxci_codec_and_bind_state();
    if (g_fail) {
        fprintf(stderr, "companion-protocol: %d/%d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("companion-protocol: %d checks passed\n", g_checks);
    return 0;
}
