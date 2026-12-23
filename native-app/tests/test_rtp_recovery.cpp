// Deterministic host tests for RtpRecovery: silence watchdog NACK/PLI expiry, paused gating,
// reordering/recovery and RFC 4588 RTX unwrapping with injected time and send callbacks.
#include <arpa/inet.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "adapters/transport/webrtc/rtp_recovery.hpp"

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

namespace {

constexpr uint32_t kSsrc = 0x11223344u;

rtc::message_ptr make_rtp(uint16_t seq, uint8_t pt, uint32_t ts = 0, const std::vector<uint8_t> &payload = {}) {
    rtc::binary data(12 + payload.size());
    auto *p = reinterpret_cast<uint8_t *>(data.data());
    p[0] = 0x80;
    p[1] = static_cast<uint8_t>(pt & 0x7f);
    const uint16_t seq_be = htons(seq);
    memcpy(p + 2, &seq_be, sizeof seq_be);
    const uint32_t ts_be = htonl(ts);
    memcpy(p + 4, &ts_be, sizeof ts_be);
    const uint32_t ssrc_be = htonl(kSsrc);
    memcpy(p + 8, &ssrc_be, sizeof ssrc_be);
    if (!payload.empty()) memcpy(p + 12, payload.data(), payload.size());
    return rtc::make_message(std::move(data), rtc::Message::Binary);
}

uint16_t rtp_seq(const rtc::message_ptr &msg) {
    const auto *p = reinterpret_cast<const uint8_t *>(msg->data());
    return static_cast<uint16_t>((static_cast<uint16_t>(p[2]) << 8) | p[3]);
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

rtc::message_vector feed(RtpRecovery &recovery, const rtc::message_callback &send, rtc::message_ptr msg) {
    rtc::message_vector messages;
    messages.push_back(std::move(msg));
    recovery.incoming(messages, send);
    return messages;
}

struct SentCapture {
    std::vector<rtc::message_ptr> messages;

    rtc::message_callback callback() {
        return [this](rtc::message_ptr msg) { messages.push_back(std::move(msg)); };
    }

    size_t count_rtcp(uint8_t pt) const {
        size_t n = 0;
        for (const auto &msg : messages) {
            if (msg->type != rtc::Message::Control || msg->size() < 2) continue;
            const auto *p = reinterpret_cast<const uint8_t *>(msg->data());
            if (p[1] == pt) n++;
        }
        return n;
    }
};

void test_silence_watchdog_retries_and_expires() {
    RtpRecovery::Config cfg;
    cfg.max_wait = std::chrono::milliseconds(60);
    cfg.nack_retry = std::chrono::milliseconds(20);
    cfg.max_nacks = 2;
    cfg.max_queue_packets = 8;
    cfg.max_missing_packets = 16;
    RtpRecovery recovery(cfg);
    int wakes = 0, losses = 0;
    recovery.on_watchdog_needed([&] { wakes++; });
    recovery.on_loss([&] { losses++; });
    SentCapture sent;
    const rtc::message_callback send = sent.callback();

    auto first = feed(recovery, send, make_rtp(10, 99));
    CHECK_EQ(first.size(), 1u);
    CHECK_EQ(rtp_seq(first[0]), 10u);

    // A gap appears and then media goes silent: the watchdog must own retries/expiry.
    auto second = feed(recovery, send, make_rtp(12, 99));
    CHECK(second.empty());
    CHECK_EQ(recovery.stats().packets.load(), uint64_t(2));
    CHECK_EQ(recovery.stats().missing.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(0));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(0));
    CHECK_EQ(sent.count_rtcp(205), size_t(1));  // immediate NACK
    CHECK_EQ(sent.count_rtcp(206), size_t(0));
    CHECK_EQ(wakes, 1);
    CHECK_EQ(losses, 0);

    const int64_t now_ms = steady_now_ms();
    const int64_t deadline = recovery.next_deadline_ms(now_ms);
    CHECK(deadline >= now_ms);
    CHECK(deadline <= now_ms + 60);

    // First retry after nack_retry_ms, still silent.
    recovery.tick(now_ms + 25);
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(2));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(0));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(0));
    CHECK_EQ(sent.count_rtcp(205), size_t(2));
    const int64_t next = recovery.next_deadline_ms(now_ms + 25);
    CHECK(next >= now_ms + 25);
    CHECK(next <= now_ms + 60);

    // max_nacks reached: no more NACKs; expiry skips only the expired gap, keeps the later
    // buffered packet for the next incoming call, and sends one rate-limited PLI.
    recovery.tick(now_ms + 70);
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(2));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
    CHECK_EQ(sent.count_rtcp(206), size_t(1));
    CHECK_EQ(losses, 1);
    CHECK_EQ(recovery.next_deadline_ms(now_ms + 70), int64_t(-1));
    const RecoverySnapshot snap = recovery.snapshot(now_ms + 70);
    CHECK_EQ(snap.reorder_buffer, uint32_t(1));  // later packet retained, not cleared
    CHECK_EQ(snap.pending_missing, uint32_t(0));
    CHECK_EQ(snap.holds.holds, uint64_t(1));
    CHECK_EQ(snap.holds.recovered, uint64_t(0));
    CHECK_EQ(snap.holds.wait_expired, uint64_t(0));
    CHECK_EQ(snap.holds.nack_exhausted, uint64_t(1));
    CHECK(snap.holds.last_hold_ms >= 60u);
    CHECK_EQ(snap.holds.max_hold_ms, snap.holds.last_hold_ms);

    // Idle after expiry: tick is a no-op, no duplicate PLI/NACK and no busy deadline.
    recovery.tick(now_ms + 5000);
    CHECK_EQ(sent.count_rtcp(205), size_t(2));
    CHECK_EQ(sent.count_rtcp(206), size_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(losses, 1);
}

void test_watchdog_respects_max_nacks_and_pause() {
    RtpRecovery::Config cfg;
    cfg.max_wait = std::chrono::milliseconds(60);
    cfg.nack_retry = std::chrono::milliseconds(20);
    cfg.max_nacks = 1;
    cfg.max_queue_packets = 8;
    RtpRecovery recovery(cfg);
    int losses = 0;
    recovery.on_loss([&] { losses++; });
    SentCapture sent;
    const rtc::message_callback send = sent.callback();

    feed(recovery, send, make_rtp(10, 99));
    auto gap = feed(recovery, send, make_rtp(12, 99));
    CHECK(gap.empty());
    const int64_t now_ms = steady_now_ms();
    recovery.tick(now_ms + 30);  // max_nacks already reached at initial NACK
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(0));
    CHECK_EQ(sent.count_rtcp(205), size_t(1));
    recovery.tick(now_ms + 70);
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(losses, 1);
    CHECK_EQ(sent.count_rtcp(206), size_t(1));

    // Paused/background: incoming packets and watchdog ticks do no recovery work.
    RtpRecovery paused(cfg);
    int paused_losses = 0;
    paused.on_loss([&] { paused_losses++; });
    SentCapture paused_sent;
    const rtc::message_callback paused_send = paused_sent.callback();
    paused.set_paused(true, now_ms);
    auto dropped = feed(paused, paused_send, make_rtp(10, 99));
    CHECK(dropped.empty());
    CHECK_EQ(paused.stats().packets.load(), uint64_t(0));
    CHECK_EQ(paused.stats().missing.load(), uint64_t(0));
    paused.tick(now_ms + 5000);
    CHECK(paused_sent.messages.empty());
    CHECK_EQ(paused_losses, 0);
    CHECK_EQ(paused.next_deadline_ms(now_ms + 5000), int64_t(-1));

    paused.set_paused(false, now_ms + 5000);
    auto resumed = feed(paused, paused_send, make_rtp(10, 99));
    CHECK_EQ(resumed.size(), 1u);
    CHECK_EQ(rtp_seq(resumed[0]), 10u);
}

void test_recovery_hold_metrics() {
    using Clock = std::chrono::steady_clock;
    int64_t fake_ms = 1000;
    auto set_clock = [&fake_ms](RtpRecovery::Config &cfg) {
        cfg.now_fn = [&fake_ms] { return Clock::time_point(std::chrono::milliseconds(fake_ms)); };
    };
    auto hold_sum = [](const RecoveryHoldStats &h) {
        return h.recovered + h.wait_expired + h.nack_exhausted + h.memory_bound + h.overdue;
    };

    // In-time recovery: missing packet arrives before the wait deadline.
    {
        RtpRecovery::Config cfg;
        cfg.max_wait = std::chrono::milliseconds(500);
        cfg.nack_retry = std::chrono::milliseconds(100);
        cfg.max_nacks = 3;
        cfg.max_queue_packets = 8;
        cfg.max_missing_packets = 16;
        set_clock(cfg);
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        fake_ms = 1000;
        feed(recovery, send, make_rtp(10, 99));
        fake_ms = 1020;
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        const RecoverySnapshot held = recovery.snapshot(fake_ms);
        CHECK_EQ(held.holds.holds, uint64_t(0));
        CHECK_EQ(held.reorder_buffer, uint32_t(1));
        fake_ms = 1040;
        auto late = feed(recovery, send, make_rtp(11, 99));
        CHECK_EQ(late.size(), 2u);
        const RecoverySnapshot snap = recovery.snapshot(fake_ms);
        CHECK_EQ(snap.holds.holds, uint64_t(1));
        CHECK_EQ(snap.holds.recovered, uint64_t(1));
        CHECK_EQ(snap.holds.wait_expired, uint64_t(0));
        CHECK_EQ(snap.holds.nack_exhausted, uint64_t(0));
        CHECK_EQ(snap.holds.memory_bound, uint64_t(0));
        CHECK_EQ(snap.holds.overdue, uint64_t(0));
        CHECK_EQ(hold_sum(snap.holds), snap.holds.holds);
        CHECK_EQ(snap.holds.last_hold_ms, 20u);
        CHECK_EQ(snap.holds.max_hold_ms, 20u);
    }

    // Wait expired before NACK retries were exhausted.
    {
        RtpRecovery::Config cfg;
        cfg.max_wait = std::chrono::milliseconds(60);
        cfg.nack_retry = std::chrono::milliseconds(50);
        cfg.max_nacks = 3;
        cfg.max_queue_packets = 8;
        cfg.max_missing_packets = 16;
        set_clock(cfg);
        RtpRecovery recovery(cfg);
        int losses = 0;
        recovery.on_loss([&] { losses++; });
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        fake_ms = 2000;
        feed(recovery, send, make_rtp(10, 99));
        fake_ms = 2100;
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        recovery.tick(2165);
        CHECK_EQ(losses, 1);
        CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
        const RecoverySnapshot snap = recovery.snapshot(2165);
        CHECK_EQ(snap.holds.holds, uint64_t(1));
        CHECK_EQ(snap.holds.recovered, uint64_t(0));
        CHECK_EQ(snap.holds.wait_expired, uint64_t(1));
        CHECK_EQ(snap.holds.nack_exhausted, uint64_t(0));
        CHECK_EQ(snap.holds.memory_bound, uint64_t(0));
        CHECK_EQ(snap.holds.overdue, uint64_t(0));
        CHECK_EQ(hold_sum(snap.holds), snap.holds.holds);
        CHECK_EQ(snap.holds.last_hold_ms, 65u);
        CHECK_EQ(snap.holds.max_hold_ms, 65u);
    }

    // All NACK retries used before the wait deadline.
    {
        RtpRecovery::Config cfg;
        cfg.max_wait = std::chrono::milliseconds(60);
        cfg.nack_retry = std::chrono::milliseconds(20);
        cfg.max_nacks = 2;
        cfg.max_queue_packets = 8;
        cfg.max_missing_packets = 16;
        set_clock(cfg);
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        fake_ms = 3000;
        feed(recovery, send, make_rtp(10, 99));
        fake_ms = 3100;
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        recovery.tick(3125);
        CHECK_EQ(recovery.stats().nacks.load(), uint64_t(2));
        CHECK_EQ(recovery.snapshot(3125).holds.holds, uint64_t(0));
        recovery.tick(3170);
        const RecoverySnapshot snap = recovery.snapshot(3170);
        CHECK_EQ(snap.holds.holds, uint64_t(1));
        CHECK_EQ(snap.holds.recovered, uint64_t(0));
        CHECK_EQ(snap.holds.wait_expired, uint64_t(0));
        CHECK_EQ(snap.holds.nack_exhausted, uint64_t(1));
        CHECK_EQ(snap.holds.memory_bound, uint64_t(0));
        CHECK_EQ(snap.holds.overdue, uint64_t(0));
        CHECK_EQ(hold_sum(snap.holds), snap.holds.holds);
        CHECK_EQ(snap.holds.last_hold_ms, 70u);
        CHECK_EQ(snap.holds.max_hold_ms, 70u);
    }

    // Reorder buffer bound drops the gap before its wait deadline.
    {
        RtpRecovery::Config cfg;
        cfg.max_wait = std::chrono::milliseconds(500);
        cfg.nack_retry = std::chrono::milliseconds(100);
        cfg.max_nacks = 3;
        cfg.max_queue_packets = 1;
        cfg.max_missing_packets = 16;
        set_clock(cfg);
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        fake_ms = 4000;
        feed(recovery, send, make_rtp(10, 99));
        fake_ms = 4010;
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        fake_ms = 4020;
        (void)feed(recovery, send, make_rtp(13, 99));
        const RecoverySnapshot snap = recovery.snapshot(4020);
        CHECK_EQ(snap.holds.holds, uint64_t(1));
        CHECK_EQ(snap.holds.recovered, uint64_t(0));
        CHECK_EQ(snap.holds.wait_expired, uint64_t(0));
        CHECK_EQ(snap.holds.nack_exhausted, uint64_t(0));
        CHECK_EQ(snap.holds.memory_bound, uint64_t(1));
        CHECK_EQ(snap.holds.overdue, uint64_t(0));
        CHECK_EQ(hold_sum(snap.holds), snap.holds.holds);
        CHECK_EQ(snap.holds.last_hold_ms, 10u);
        CHECK_EQ(snap.holds.max_hold_ms, 10u);
    }

    // Missing packet arrives after the wait deadline: overdue, not a clean recovery.
    {
        RtpRecovery::Config cfg;
        cfg.max_wait = std::chrono::milliseconds(60);
        cfg.nack_retry = std::chrono::milliseconds(50);
        cfg.max_nacks = 3;
        cfg.max_queue_packets = 8;
        cfg.max_missing_packets = 16;
        set_clock(cfg);
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        fake_ms = 5000;
        feed(recovery, send, make_rtp(10, 99));
        fake_ms = 5100;
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        fake_ms = 5170;
        auto late = feed(recovery, send, make_rtp(11, 99));
        CHECK_EQ(late.size(), 2u);
        CHECK_EQ(recovery.stats().recovered.load(), uint64_t(1));
        const RecoverySnapshot snap = recovery.snapshot(5170);
        CHECK_EQ(snap.holds.holds, uint64_t(1));
        CHECK_EQ(snap.holds.recovered, uint64_t(0));
        CHECK_EQ(snap.holds.wait_expired, uint64_t(0));
        CHECK_EQ(snap.holds.nack_exhausted, uint64_t(0));
        CHECK_EQ(snap.holds.memory_bound, uint64_t(0));
        CHECK_EQ(snap.holds.overdue, uint64_t(1));
        CHECK_EQ(hold_sum(snap.holds), snap.holds.holds);
        CHECK_EQ(snap.holds.last_hold_ms, 70u);
        CHECK_EQ(snap.holds.max_hold_ms, 70u);
    }
}

void test_reordering_rtx_and_wrap() {
    RtpRecovery::Config cfg;
    cfg.max_wait = std::chrono::milliseconds(500);
    cfg.nack_retry = std::chrono::milliseconds(100);
    cfg.max_nacks = 3;
    cfg.rtx_to_media = {{100, 99}};
    cfg.max_queue_packets = 8;
    cfg.max_missing_packets = 16;

    // Late in-order packet recovers the gap and releases buffered packets in order.
    {
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        feed(recovery, send, make_rtp(10, 99));
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        CHECK_EQ(recovery.stats().missing.load(), uint64_t(1));
        CHECK_EQ(recovery.stats().nacks.load(), uint64_t(1));
        auto late = feed(recovery, send, make_rtp(11, 99));
        CHECK_EQ(late.size(), 2u);
        CHECK_EQ(rtp_seq(late[0]), 11u);
        CHECK_EQ(rtp_seq(late[1]), 12u);
        CHECK_EQ(recovery.stats().recovered.load(), uint64_t(1));
        CHECK_EQ(recovery.stats().packets.load(), uint64_t(3));
        CHECK_EQ(recovery.stats().lost.load(), uint64_t(0));
        CHECK_EQ(recovery.next_deadline_ms(steady_now_ms()), int64_t(-1));
    }

    // RTX packet wraps the original sequence number and payload type.
    {
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        feed(recovery, send, make_rtp(10, 99));
        CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
        const std::vector<uint8_t> rtx_body = {0, 11, 0xaa, 0xbb};
        auto recovered = feed(recovery, send, make_rtp(500, 100, 0, rtx_body));
        CHECK_EQ(recovered.size(), 2u);
        CHECK_EQ(recovered[0]->size(), size_t(14));
        const auto *p = reinterpret_cast<const uint8_t *>(recovered[0]->data());
        CHECK_EQ(uint8_t(p[1] & 0x7f), uint8_t(99));
        CHECK_EQ(rtp_seq(recovered[0]), 11u);
        CHECK_EQ(rtp_seq(recovered[1]), 12u);
        CHECK_EQ(recovery.stats().rtx.load(), uint64_t(1));
        CHECK_EQ(recovery.stats().recovered.load(), uint64_t(1));
        CHECK_EQ(recovery.stats().packets.load(), uint64_t(3));
        CHECK_EQ(recovery.stats().lost.load(), uint64_t(0));
    }

    // 16-bit sequence wrap: 65535 -> missing 0 -> 1 releases in wrapped order.
    {
        RtpRecovery recovery(cfg);
        SentCapture sent;
        const rtc::message_callback send = sent.callback();
        auto first = feed(recovery, send, make_rtp(65535, 99));
        CHECK_EQ(first.size(), 1u);
        CHECK_EQ(rtp_seq(first[0]), 65535u);
        CHECK(feed(recovery, send, make_rtp(1, 99)).empty());
        CHECK_EQ(recovery.stats().missing.load(), uint64_t(1));
        auto wrapped = feed(recovery, send, make_rtp(0, 99));
        CHECK_EQ(wrapped.size(), 2u);
        CHECK_EQ(rtp_seq(wrapped[0]), 0u);
        CHECK_EQ(rtp_seq(wrapped[1]), 1u);
        CHECK_EQ(recovery.stats().recovered.load(), uint64_t(1));
        CHECK_EQ(recovery.stats().lost.load(), uint64_t(0));
    }
}

void test_watchdog_expiry_keeps_later_packets() {
    using Clock = std::chrono::steady_clock;
    int64_t fake_ms = 1000;
    RtpRecovery::Config cfg;
    cfg.max_wait = std::chrono::milliseconds(60);
    cfg.nack_retry = std::chrono::milliseconds(20);
    cfg.max_nacks = 2;
    cfg.max_queue_packets = 8;
    cfg.max_missing_packets = 16;
    cfg.now_fn = [&fake_ms] { return Clock::time_point(std::chrono::milliseconds(fake_ms)); };
    RtpRecovery recovery(cfg);
    int losses = 0;
    recovery.on_loss([&] { losses++; });
    SentCapture sent;
    const rtc::message_callback send = sent.callback();

    fake_ms = 1000;
    auto first = feed(recovery, send, make_rtp(10, 99));
    CHECK_EQ(first.size(), 1u);
    fake_ms = 1010;
    CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
    CHECK_EQ(recovery.stats().missing.load(), uint64_t(1));
    fake_ms = 1075;
    recovery.tick(1075);
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(losses, 1);
    const RecoverySnapshot held = recovery.snapshot(1075);
    CHECK_EQ(held.reorder_buffer, uint32_t(1));  // packet 12 kept
    CHECK_EQ(held.pending_missing, uint32_t(0));
    CHECK_EQ(held.holds.holds, uint64_t(1));
    CHECK_EQ(held.holds.nack_exhausted, uint64_t(1));
    CHECK_EQ(held.holds.last_hold_ms, 65u);

    // The next incoming packet releases buffered 12 in order together with 13; a late 11 is ignored.
    fake_ms = 1090;
    auto released = feed(recovery, send, make_rtp(13, 99));
    CHECK_EQ(released.size(), 2u);
    CHECK_EQ(rtp_seq(released[0]), 12u);
    CHECK_EQ(rtp_seq(released[1]), 13u);
    CHECK_EQ(recovery.stats().packets.load(), uint64_t(3));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));  // 200 ms rate limit suppresses duplicate
    CHECK_EQ(losses, 1);
    CHECK_EQ(recovery.next_deadline_ms(1090), int64_t(-1));
    fake_ms = 1095;
    CHECK(feed(recovery, send, make_rtp(11, 99)).empty());
    CHECK_EQ(recovery.stats().packets.load(), uint64_t(3));

    // Ordering continues cleanly after the skip: a new gap recovers normally.
    fake_ms = 1100;
    CHECK(feed(recovery, send, make_rtp(15, 99)).empty());
    CHECK_EQ(recovery.stats().missing.load(), uint64_t(2));
    CHECK_EQ(recovery.snapshot(1100).pending_missing, uint32_t(1));
    fake_ms = 1110;
    auto next = feed(recovery, send, make_rtp(14, 99));
    CHECK_EQ(next.size(), 2u);
    CHECK_EQ(rtp_seq(next[0]), 14u);
    CHECK_EQ(rtp_seq(next[1]), 15u);
    CHECK_EQ(recovery.stats().recovered.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
}

void test_bounded_nack_retries_and_expiry() {
    using Clock = std::chrono::steady_clock;
    int64_t fake_ms = 1000;
    RtpRecovery::Config cfg;
    cfg.max_wait = std::chrono::milliseconds(300);
    cfg.nack_retry = std::chrono::milliseconds(20);  // keep default max_nacks = 10
    cfg.max_queue_packets = 8;
    cfg.max_missing_packets = 16;
    cfg.now_fn = [&fake_ms] { return Clock::time_point(std::chrono::milliseconds(fake_ms)); };
    RtpRecovery recovery(cfg);
    int losses = 0;
    recovery.on_loss([&] { losses++; });
    SentCapture sent;
    const rtc::message_callback send = sent.callback();

    fake_ms = 1000;
    feed(recovery, send, make_rtp(10, 99));
    fake_ms = 1010;
    CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(1));  // immediate NACK
    for (int step = 1; step <= 12; step++) {
        fake_ms = 1010 + static_cast<int64_t>(step) * 20;
        recovery.tick(fake_ms);
        const uint64_t expected = static_cast<uint64_t>(step + 1 <= 10 ? step + 1 : 10);
        CHECK_EQ(recovery.stats().nacks.load(), expected);
        CHECK_EQ(recovery.stats().plis.load(), uint64_t(0));
        CHECK_EQ(recovery.stats().lost.load(), uint64_t(0));
    }
    CHECK_EQ(sent.count_rtcp(205), size_t(10));
    CHECK_EQ(losses, 0);

    fake_ms = 1310;  // 300 ms after the gap opened
    recovery.tick(fake_ms);
    CHECK_EQ(recovery.stats().nacks.load(), uint64_t(10));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
    CHECK_EQ(sent.count_rtcp(206), size_t(1));
    CHECK_EQ(losses, 1);
    const RecoverySnapshot snap = recovery.snapshot(1310);
    CHECK_EQ(snap.holds.holds, uint64_t(1));
    CHECK_EQ(snap.holds.nack_exhausted, uint64_t(1));
    CHECK_EQ(snap.holds.last_hold_ms, 300u);
    CHECK_EQ(snap.reorder_buffer, uint32_t(1));
}

void test_watchdog_skips_all_expired_gaps_with_buffered_packets() {
    using Clock = std::chrono::steady_clock;
    int64_t fake_ms = 1000;
    RtpRecovery::Config cfg;
    cfg.max_wait = std::chrono::milliseconds(60);
    cfg.nack_retry = std::chrono::milliseconds(20);
    cfg.max_nacks = 2;
    cfg.max_queue_packets = 8;
    cfg.max_missing_packets = 16;
    cfg.now_fn = [&fake_ms] { return Clock::time_point(std::chrono::milliseconds(fake_ms)); };
    RtpRecovery recovery(cfg);
    int losses = 0;
    recovery.on_loss([&] { losses++; });
    SentCapture sent;
    const rtc::message_callback send = sent.callback();

    // Repro: 10 released, then 12 and 16 leave gaps {11}, {13,14,15} with buffered {12,16}.
    fake_ms = 1000;
    CHECK_EQ(feed(recovery, send, make_rtp(10, 99)).size(), 1u);
    fake_ms = 1010;
    CHECK(feed(recovery, send, make_rtp(12, 99)).empty());
    fake_ms = 1020;
    CHECK(feed(recovery, send, make_rtp(16, 99)).empty());
    CHECK_EQ(recovery.stats().missing.load(), uint64_t(4));
    RecoverySnapshot snap = recovery.snapshot(1020);
    CHECK_EQ(snap.reorder_buffer, uint32_t(2));
    CHECK_EQ(snap.pending_missing, uint32_t(4));
    CHECK_EQ(recovery.next_deadline_ms(1020), int64_t(1030));  // NACK retry for gap 11

    // Gap 11 expires at 1070, later gaps at 1080. First tick skips only 11, keeps 12/16 and
    // schedules the later missing entries even though next_ is now buffered and NACKs are done.
    fake_ms = 1075;
    recovery.tick(1075);
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(1));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(losses, 1);
    snap = recovery.snapshot(1075);
    CHECK_EQ(snap.reorder_buffer, uint32_t(2));
    CHECK_EQ(snap.pending_missing, uint32_t(3));
    CHECK_EQ(snap.holds.holds, uint64_t(1));
    CHECK_EQ(snap.holds.nack_exhausted, uint64_t(1));
    CHECK_EQ(snap.holds.last_hold_ms, 65u);
    CHECK_EQ(recovery.next_deadline_ms(1075), int64_t(1080));

    // Later gaps expire without any incoming packets; all are removed, buffered packets kept,
    // PLI stays rate-limited and hold/lost stats cover every skipped gap.
    fake_ms = 1080;
    recovery.tick(1080);
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(4));
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));
    CHECK_EQ(losses, 2);
    snap = recovery.snapshot(1080);
    CHECK_EQ(snap.reorder_buffer, uint32_t(2));
    CHECK_EQ(snap.pending_missing, uint32_t(0));
    CHECK_EQ(snap.holds.holds, uint64_t(4));
    CHECK_EQ(snap.holds.nack_exhausted, uint64_t(4));
    CHECK_EQ(snap.holds.recovered, uint64_t(0));
    CHECK_EQ(snap.holds.wait_expired, uint64_t(0));
    CHECK_EQ(snap.holds.memory_bound, uint64_t(0));
    CHECK_EQ(snap.holds.last_hold_ms, 60u);
    CHECK_EQ(snap.holds.max_hold_ms, 65u);
    CHECK_EQ(recovery.next_deadline_ms(1080), int64_t(-1));

    // More silence is a no-op; no duplicate PLI/NACK.
    const size_t rtcp_before = sent.messages.size();
    recovery.tick(1500);
    CHECK_EQ(sent.messages.size(), rtcp_before);
    CHECK_EQ(recovery.stats().plis.load(), uint64_t(1));

    // Next incoming packet releases the retained 12 and 16 in sequence order together with 17.
    fake_ms = 1090;
    auto released = feed(recovery, send, make_rtp(17, 99));
    CHECK_EQ(released.size(), 3u);
    CHECK_EQ(rtp_seq(released[0]), 12u);
    CHECK_EQ(rtp_seq(released[1]), 16u);
    CHECK_EQ(rtp_seq(released[2]), 17u);
    CHECK_EQ(recovery.stats().packets.load(), uint64_t(4));
    CHECK_EQ(recovery.stats().lost.load(), uint64_t(4));
    CHECK_EQ(recovery.snapshot(1090).reorder_buffer, uint32_t(0));
    CHECK_EQ(recovery.next_deadline_ms(1090), int64_t(-1));
}

}  // namespace

int main() {
    test_silence_watchdog_retries_and_expires();
    test_watchdog_respects_max_nacks_and_pause();
    test_recovery_hold_metrics();
    test_reordering_rtx_and_wrap();
    test_watchdog_expiry_keeps_later_packets();
    test_watchdog_skips_all_expired_gaps_with_buffered_packets();
    test_bounded_nack_retries_and_expiry();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
