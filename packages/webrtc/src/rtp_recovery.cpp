#include "rtp_recovery.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

#include "ports/log_port.hpp"

namespace xs {

using clock_type = std::chrono::steady_clock;

namespace {
int64_t steady_ms(clock_type::time_point tp) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}
}  // namespace

RtpRecovery::RtpRecovery(Config config) : config_(std::move(config)), metrics_enabled_(config_.metrics_enabled) {
    config_.max_queue_packets = std::min(config_.max_queue_packets, RingTable<BufferedPacket>::kCapacity);
    config_.max_missing_packets = std::min(config_.max_missing_packets, RingTable<Missing>::kCapacity);
    // Test hook: XS_TEST_DROP=<percent> drops that share of incoming (non-RTX) media packets.
    if (const char *d = getenv("XS_TEST_DROP")) {
        test_drop_percent_ = atof(d);
        LOGW("rtp", "TEST: dropping %.1f%% of incoming video packets", test_drop_percent_);
    }
}

application::RecoveryTiming RtpRecovery::timing() const {
    const int rtt = rtt_ms_.load();
    const int gap = metrics_enabled_ ? static_cast<int>(metrics_.last_gap_ms()) : 0;
    application::RecoveryTiming t = config_.timing_policy
                                        ? config_.timing_policy(rtt, gap)
                                        : application::recovery_timing(rtt, gap, config_.max_nacks);
    if (config_.max_wait.count() > 0) t.max_wait_ms = static_cast<unsigned>(config_.max_wait.count());
    if (config_.nack_retry.count() > 0) t.nack_retry_ms = static_cast<unsigned>(config_.nack_retry.count());
    if (t.max_wait_ms == 0) t.max_wait_ms = application::recovery_max_wait_ms(rtt, gap);
    if (t.nack_retry_ms == 0) t.nack_retry_ms = application::recovery_nack_retry_ms(rtt);
    if (t.max_nacks <= 0) t.max_nacks = 1;
    return t;
}

void RtpRecovery::set_metrics_enabled(bool enabled, int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    metrics_enabled_ = enabled;
    if (enabled) metrics_.start(now_ms, counters_snapshot());
    else metrics_.reset();
}

bool RtpRecovery::metrics_enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return metrics_enabled_;
}

void RtpRecovery::set_paused(bool paused, int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    paused_ = paused;
    if (paused) {
        buffer_.clear();
        missing_.clear();
        started_ = false;
        next_ = 0;
        highest_ = -1;
        cancel_hold_locked();
    }
    if (metrics_enabled_) metrics_.start(now_ms, counters_snapshot());
}

bool RtpRecovery::paused() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return paused_;
}

RecoveryCounters RtpRecovery::counters_snapshot() const {
    RecoveryCounters c;
    c.packets = stats_.packets.load();
    c.missing = stats_.missing.load();
    c.recovered = stats_.recovered.load();
    c.rtx = stats_.rtx.load();
    c.lost = stats_.lost.load();
    c.nacks = stats_.nacks.load();
    c.plis = stats_.plis.load();
    return c;
}

RecoverySnapshot RtpRecovery::snapshot(int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    RecoverySnapshot out;
    out.counters = counters_snapshot();
    out.holds = hold_stats_;
    out.window = metrics_enabled_ ? metrics_.snapshot(now_ms, out.counters) : WindowMetrics{};
    out.reorder_buffer = static_cast<uint32_t>(std::min<size_t>(buffer_.size(), 0xffffffffu));
    out.pending_missing = static_cast<uint32_t>(std::min<size_t>(missing_.size(), 0xffffffffu));
    return out;
}

WindowMetrics RtpRecovery::take_window_metrics(int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!metrics_enabled_) return {};
    return metrics_.take_window(now_ms, counters_snapshot());
}

void RtpRecovery::on_watchdog_needed(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    watchdog_wake_ = std::move(cb);
}

void RtpRecovery::tick(int64_t now_ms, const rtc::message_callback &send) {
    std::lock_guard<std::mutex> lock(mutex_);
    tick_locked(now_ms, send);
}

void RtpRecovery::tick(int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    tick_locked(now_ms, watchdog_send_);
}

int64_t RtpRecovery::next_deadline_ms(int64_t now_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (paused_ || !started_ || missing_.empty()) return -1;
    const application::RecoveryTiming wait = timing();
    const bool over_memory = buffer_.size() > config_.max_queue_packets ||
                             missing_.size() > config_.max_missing_packets;
    if (over_memory) return now_ms;
    int64_t best = std::numeric_limits<int64_t>::max();
    missing_.for_each([&](int64_t, const Missing &miss) {
        if (miss.nacks < wait.max_nacks) {
            int64_t due = steady_ms(miss.last_nack) + static_cast<int64_t>(wait.nack_retry_ms);
            if (due < now_ms) due = now_ms;
            best = std::min(best, due);
        }
        int64_t expiry = steady_ms(miss.first) + static_cast<int64_t>(wait.max_wait_ms);
        if (expiry < now_ms) expiry = now_ms;
        best = std::min(best, expiry);
    });
    return best == std::numeric_limits<int64_t>::max() ? -1 : best;
}

// Extend a 16-bit sequence number to 64 bits, choosing the value nearest the newest seen.
int64_t RtpRecovery::unwrap(uint16_t seq) {
    if (highest_ < 0) return seq;
    int64_t base = highest_ & ~int64_t{0xffff};
    int64_t candidate = base | seq;
    if (candidate - highest_ > 0x8000) candidate -= 0x10000;
    else if (highest_ - candidate > 0x8000) candidate += 0x10000;
    return candidate;
}

// RFC 4588: RTX payload = original sequence number (2 bytes) + original payload.
rtc::message_ptr RtpRecovery::unwrap_rtx(const rtc::message_ptr &msg, uint8_t media_pt) {
    auto *h = reinterpret_cast<const rtc::RtpHeader *>(msg->data());
    size_t hdr = h->getSize(msg->size()), total = msg->size();
    if (total < hdr + 2 || media_ssrc_ == 0) return nullptr;
    const auto *body = reinterpret_cast<const uint8_t *>(msg->data()) + hdr;
    uint16_t osn = static_cast<uint16_t>(body[0] << 8 | body[1]);

    rtc::binary out(total - 2);
    memcpy(out.data(), msg->data(), hdr);
    memcpy(out.data() + hdr, msg->data() + hdr + 2, total - hdr - 2);
    auto *oh = reinterpret_cast<rtc::RtpHeader *>(out.data());
    oh->setSeqNumber(osn);
    oh->setPayloadType(media_pt);
    oh->setSsrc(media_ssrc_);
    return rtc::make_message(std::move(out), rtc::Message::Binary);
}

// RFC 4585 Generic NACK: PT=205 FMT=1; FCI = (PID, BLP) pairs covering 17 seqs each.
void RtpRecovery::send_nack(const std::vector<int64_t> &seqs, const rtc::message_callback &send) {
    if (seqs.empty() || media_ssrc_ == 0) return;
    std::vector<std::pair<uint16_t, uint16_t>> parts;
    for (int64_t s : seqs) {
        if (!parts.empty()) {
            int diff = static_cast<uint16_t>(static_cast<uint16_t>(s) - parts.back().first);
            if (diff >= 1 && diff <= 16) {
                parts.back().second |= static_cast<uint16_t>(1u << (diff - 1));
                continue;
            }
        }
        parts.emplace_back(static_cast<uint16_t>(s), 0);
    }
    size_t words = 2 + parts.size();  // sender SSRC + media SSRC + FCI
    rtc::binary pkt(4 * (words + 1));
    auto *p = reinterpret_cast<uint8_t *>(pkt.data());
    p[0] = 0x80 | 1;
    p[1] = 205;
    uint16_t len = htons(static_cast<uint16_t>(words));
    memcpy(p + 2, &len, 2);
    uint32_t sender = htonl(1), media = htonl(media_ssrc_);
    memcpy(p + 4, &sender, 4);
    memcpy(p + 8, &media, 4);
    for (size_t i = 0; i < parts.size(); i++) {
        uint16_t pid = htons(parts[i].first), blp = htons(parts[i].second);
        memcpy(p + 12 + 4 * i, &pid, 2);
        memcpy(p + 14 + 4 * i, &blp, 2);
    }
    try {
        send(rtc::make_message(std::move(pkt), rtc::Message::Control));
    } catch (const std::exception &e) {
        LOGW("rtp", "NACK send failed: %s", e.what());
        return;
    }
    stats_.nacks++;
}

// RFC 4585 Picture Loss Indication: PT=206 FMT=1. Rate-limited.
void RtpRecovery::send_pli(const rtc::message_callback &send, clock_type::time_point now) {
    if (media_ssrc_ == 0 || now - last_pli_ < std::chrono::milliseconds(200)) return;
    rtc::binary pkt(12);
    auto *p = reinterpret_cast<uint8_t *>(pkt.data());
    p[0] = 0x80 | 1;
    p[1] = 206;
    uint16_t len = htons(2);
    memcpy(p + 2, &len, 2);
    uint32_t sender = htonl(1), media = htonl(media_ssrc_);
    memcpy(p + 4, &sender, 4);
    memcpy(p + 8, &media, 4);
    try {
        send(rtc::make_message(std::move(pkt), rtc::Message::Control));
    } catch (const std::exception &e) {
        LOGW("rtp", "PLI send failed: %s", e.what());
        return;
    }
    last_pli_ = now;
    stats_.plis++;
}

RtpRecovery::HoldEnd RtpRecovery::hold_end_reason(const Missing &missing,
                                                  const application::RecoveryTiming &wait,
                                                  bool over_memory) {
    if (over_memory) return HoldEnd::MemoryBound;
    return missing.nacks >= wait.max_nacks ? HoldEnd::NackExhausted : HoldEnd::WaitExpired;
}

void RtpRecovery::start_hold_locked(int64_t seq, clock_type::time_point first) {
    if (hold_active_) {
        if (hold_seq_ == seq) return;
        cancel_hold_locked();
    }
    hold_active_ = true;
    hold_seq_ = seq;
    hold_start_ = first;
}

void RtpRecovery::finish_hold_locked(clock_type::time_point now, HoldEnd end) {
    if (!hold_active_) return;
    const int64_t raw_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - hold_start_).count();
    const uint32_t ms = raw_ms <= 0 ? 0
                        : raw_ms > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())
                            ? std::numeric_limits<uint32_t>::max()
                            : static_cast<uint32_t>(raw_ms);
    hold_stats_.holds++;
    hold_stats_.last_hold_ms = ms;
    if (ms > hold_stats_.max_hold_ms) hold_stats_.max_hold_ms = ms;
    switch (end) {
        case HoldEnd::Recovered: hold_stats_.recovered++; break;
        case HoldEnd::WaitExpired: hold_stats_.wait_expired++; break;
        case HoldEnd::NackExhausted: hold_stats_.nack_exhausted++; break;
        case HoldEnd::MemoryBound: hold_stats_.memory_bound++; break;
        case HoldEnd::Overdue: hold_stats_.overdue++; break;
    }
    hold_active_ = false;
    hold_seq_ = 0;
    hold_start_ = {};
}

void RtpRecovery::expire_gap_hold_locked(int64_t seq, const Missing &missing, clock_type::time_point now,
                                         const application::RecoveryTiming &wait, bool over_memory) {
    const HoldEnd end = hold_end_reason(missing, wait, over_memory);
    if (hold_active_ && hold_seq_ == seq) {
        finish_hold_locked(now, end);
        return;
    }
    const bool saved_active = hold_active_;
    const int64_t saved_seq = hold_seq_;
    const clock_type::time_point saved_start = hold_start_;
    hold_active_ = true;
    hold_seq_ = seq;
    hold_start_ = missing.first;
    finish_hold_locked(now, end);
    hold_active_ = saved_active;
    hold_seq_ = saved_seq;
    hold_start_ = saved_start;
}

void RtpRecovery::cancel_hold_locked() {
    hold_active_ = false;
    hold_seq_ = 0;
    hold_start_ = {};
}

void RtpRecovery::retry_nacks_locked(clock_type::time_point now, const application::RecoveryTiming &wait,
                                     std::vector<int64_t> &to_nack) {
    const auto nack_retry = std::chrono::milliseconds(wait.nack_retry_ms);
    missing_.for_each([&](int64_t seq, Missing &missing) {
        if (missing.nacks < wait.max_nacks && now - missing.last_nack >= nack_retry) {
            missing.last_nack = now;
            missing.nacks++;
            to_nack.push_back(seq);
        }
    });
}

// Releases in-order packets; skips a missing one once it has waited too long or the reorder
// memory bound is reached (bounded reorder buffer and missing map).
bool RtpRecovery::release_in_order_locked(clock_type::time_point now, const application::RecoveryTiming &wait,
                                          rtc::message_vector &out, std::vector<int64_t> *out_arrival_us) {
    const auto max_wait = std::chrono::milliseconds(wait.max_wait_ms);
    bool gave_up = false;
    while (!buffer_.empty()) {
        if (auto *packet = buffer_.find(next_)) {
            out.push_back(std::move(packet->message));
            if (out_arrival_us) out_arrival_us->push_back(packet->arrival_us);
            buffer_.erase(next_);
            next_++;
            continue;
        }
        if (auto *missing = missing_.find(next_)) {
            const bool over_memory = buffer_.size() > config_.max_queue_packets ||
                                     missing_.size() > config_.max_missing_packets;
            if (!over_memory && now - missing->first < max_wait) {
                start_hold_locked(next_, missing->first);
                break;
            }
            start_hold_locked(next_, missing->first);
            finish_hold_locked(now, hold_end_reason(*missing, wait, over_memory));
            missing_.erase(next_);
            stats_.lost++;
            gave_up = true;
            next_++;
            continue;
        }
        next_ = buffer_.first_key();
    }
    return gave_up;
}

// Media-silence watchdog: no incoming packet vector exists here to hand released packets to
// the depacketizer. Retry NACKs while gaps are still within their wait windows; when any
// missing gap expires (or memory is over bound), skip all expired gaps while keeping later
// buffered packets and ordering intact for the next incoming call, then request a fresh IDR.
// Bounded by missing_ (<= max_missing_packets) and buffer_ (<= max_queue_packets).
void RtpRecovery::tick_locked(int64_t now_ms, const rtc::message_callback &send) {
    if (!send || paused_ || !started_ || missing_.empty()) return;
    const auto now = clock_type::time_point(std::chrono::milliseconds(now_ms));
    const application::RecoveryTiming wait = timing();
    std::vector<int64_t> to_nack;
    retry_nacks_locked(now, wait, to_nack);
    if (!to_nack.empty()) {
        std::sort(to_nack.begin(), to_nack.end());
        send_nack(to_nack, send);
    }
    const auto max_wait = std::chrono::milliseconds(wait.max_wait_ms);
    bool gave_up = false;
    const bool over_memory = buffer_.size() > config_.max_queue_packets ||
                             missing_.size() > config_.max_missing_packets;
    missing_.for_each([&](int64_t seq, Missing &missing) {
        if (!over_memory && now - missing.first < max_wait) return;
        expire_gap_hold_locked(seq, missing, now, wait, over_memory);
        missing_.erase(seq);
        stats_.lost++;
        gave_up = true;
    });
    if (!gave_up) return;
    // Keep next_ pointing at the earliest undelivered buffered or still-missing sequence so
    // subsequent incoming packets release buffered data in order.
    if (!buffer_.find(next_) && !missing_.find(next_)) {
        const int64_t candidate = std::min(buffer_.first_key(), missing_.first_key());
        if (candidate != std::numeric_limits<int64_t>::max()) next_ = candidate;
        else if (highest_ >= next_) next_ = highest_ + 1;
    }
    send_pli(send, now);
    if (on_loss_) on_loss_();
}

void RtpRecovery::incoming(rtc::message_vector &messages, const rtc::message_callback &send) {
    incoming_impl(messages, send, nullptr, nullptr);
}

void RtpRecovery::incoming(rtc::message_vector &messages, const rtc::message_callback &send,
                           const std::vector<int64_t> &arrival_ms) {
    incoming_impl(messages, send, &arrival_ms, nullptr);
}

void RtpRecovery::incoming(rtc::message_vector &messages, const rtc::message_callback &send,
                           const std::vector<int64_t> &arrival_ms, std::vector<int64_t> &arrival_us) {
    incoming_impl(messages, send, &arrival_ms, &arrival_us);
}

void RtpRecovery::incoming_impl(rtc::message_vector &messages, const rtc::message_callback &send,
                                const std::vector<int64_t> *arrival_ms,
                                std::vector<int64_t> *arrival_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (paused_) {
        messages.clear();  // no depacketizer/sink work, NACK or PLI while paused/backgrounded
        if (arrival_us) arrival_us->clear();
        return;
    }
    const bool have_arrivals = arrival_ms && arrival_ms->size() >= messages.size();
    const bool have_arrivals_us = arrival_us && arrival_us->size() >= messages.size();
    auto now = config_.now_fn ? config_.now_fn() : clock_type::now();
    if (have_arrivals && !messages.empty())
        now = clock_type::time_point(std::chrono::milliseconds((*arrival_ms)[0]));
    application::RecoveryTiming wait = timing();
    rtc::message_vector out;
    std::vector<int64_t> out_arrivals_us;
    if (have_arrivals_us) out_arrivals_us.reserve(messages.size());
    std::vector<int64_t> to_nack;
    bool gave_up = false;
    bool added_missing = false;
    if (!watchdog_send_) watchdog_send_ = send;

    for (size_t i = 0; i < messages.size(); ++i) {
        auto &msg = messages[i];
        if (have_arrivals) now = clock_type::time_point(std::chrono::milliseconds((*arrival_ms)[i]));
        const int64_t pkt_arrival_us =
            have_arrivals_us ? (*arrival_us)[i] : (steady_ms(now) * 1000);
        if (msg->type == rtc::Message::Control || msg->size() < sizeof(rtc::RtpHeader)) {
            out.push_back(std::move(msg));
            if (have_arrivals_us) out_arrivals_us.push_back(pkt_arrival_us);
            continue;
        }
        auto *h = reinterpret_cast<const rtc::RtpHeader *>(msg->data());
        if (msg->size() < h->getSize(msg->size())) continue;
        uint8_t pt = h->payloadType();

        bool is_rtx = false;
        auto rtx = config_.rtx_to_media.find(pt);
        if (rtx != config_.rtx_to_media.end()) {
            is_rtx = true;
            stats_.rtx++;
            msg = unwrap_rtx(msg, rtx->second);
            if (!msg) continue;
            h = reinterpret_cast<const rtc::RtpHeader *>(msg->data());
        } else {
            media_ssrc_ = h->ssrc();
            if (test_drop_percent_ > 0) {
                static std::mt19937 rng{12345};
                if (std::uniform_real_distribution<double>(0, 100)(rng) < test_drop_percent_) continue;
            }
        }

        int64_t seq = unwrap(h->seqNumber());
        if (!started_) {
            started_ = true;
            next_ = seq;
            highest_ = seq - 1;
        }
        if (seq > highest_ + 3000 || seq < next_ - 3000) {
            // Discontinuity (stream reset): start over from here.
            LOGW("rtp", "Sequence jump %lld -> %lld, resetting", (long long) next_, (long long) seq);
            while (!buffer_.empty()) {
                const int64_t seq = buffer_.first_key();
                if (auto *packet = buffer_.find(seq)) {
                    out.push_back(std::move(packet->message));
                    if (have_arrivals_us) out_arrivals_us.push_back(packet->arrival_us);
                }
                buffer_.erase(seq);
            }
            missing_.clear();
            cancel_hold_locked();
            next_ = seq;
            highest_ = seq - 1;
        }
        if (seq < next_ || buffer_.find(seq)) continue;  // late or duplicate

        if (metrics_enabled_) {
            metrics_.on_packet(steady_ms(now), h->timestamp(), is_rtx);
            if (static_cast<unsigned>(metrics_.last_gap_ms()) > wait.max_wait_ms) wait = timing();
        }
        if (auto *missing = missing_.find(seq)) {
            if (hold_active_ && hold_seq_ == seq) {
                const auto max_wait = std::chrono::milliseconds(wait.max_wait_ms);
                const bool overdue = now - missing->first >= max_wait;
                finish_hold_locked(now, overdue ? HoldEnd::Overdue : HoldEnd::Recovered);
            }
            missing_.erase(seq);
            stats_.recovered++;
        }
        stats_.packets++;

        // Common in-order case: release directly without allocating map nodes.
        if (buffer_.empty() && missing_.empty() && seq == next_) {
            if (seq > highest_) highest_ = seq;
            out.push_back(std::move(msg));
            if (have_arrivals_us) out_arrivals_us.push_back(pkt_arrival_us);
            next_++;
            continue;
        }

        if (!buffer_.insert(seq, BufferedPacket{msg, pkt_arrival_us})) {
            stats_.lost++;
            gave_up = true;
            continue;
        }

        if (seq > highest_) {
            for (int64_t s = highest_ + 1; s < seq; s++) {
                if (buffer_.find(s)) continue;
                if (missing_.size() < config_.max_missing_packets &&
                    missing_.insert(s, Missing{now, now, 1})) {
                    to_nack.push_back(s);
                    stats_.missing++;
                    added_missing = true;
                } else {
                    // Missing map full: count the skipped gap and request a keyframe instead of
                    // silently jumping next_ past it later.
                    stats_.lost++;
                    gave_up = true;
                }
            }
            highest_ = seq;
        }
    }

    retry_nacks_locked(now, wait, to_nack);
    if (!to_nack.empty()) {
        std::sort(to_nack.begin(), to_nack.end());
        send_nack(to_nack, send);
    }
    if (release_in_order_locked(now, wait, out, have_arrivals_us ? &out_arrivals_us : nullptr))
        gave_up = true;

    if (gave_up) {
        send_pli(send, now);
        if (on_loss_) on_loss_();
    }
    messages.swap(out);
    if (arrival_us) arrival_us->swap(out_arrivals_us);
    if (added_missing && watchdog_wake_) watchdog_wake_();
}

}  // namespace xs
