// Receive-side packet-loss recovery for the video track (libdatachannel only ships the sender
// side): detects RTP sequence gaps, sends RTCP NACKs, unwraps RTX retransmissions (RFC 4588)
// and releases packets in order to the depacketizer, waiting for missing ones. If a packet can't
// be recovered in time it is skipped and a keyframe is requested (PLI).
//
// Chain it between RtcpReceivingSession and the depacketizer (incoming runs last-to-first):
//   track->setMediaHandler(depacketizer); track->chainMediaHandler(recovery);
//   track->chainMediaHandler(rtcpSession);
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <vector>

#include <rtc/rtc.hpp>

#include "atomic64.hpp"
#include "application/network_policy.hpp"
#include "application/stream_metrics.hpp"
#include "domain/stats.hpp"

namespace xs {

struct RecoveryStats {
    AtomicU64 packets{0};      // media packets received (first copy)
    AtomicU64 missing{0};      // sequence numbers detected missing
    AtomicU64 recovered{0};    // missing packets that arrived later (RTX or reordered)
    AtomicU64 rtx{0};          // RTX packets received
    AtomicU64 lost{0};         // given up on (frame damaged, keyframe requested)
    AtomicU64 nacks{0};        // NACK packets sent
    AtomicU64 plis{0};         // keyframe requests sent
};

class RtpRecovery : public rtc::MediaHandler {
public:
    struct Config {
        std::map<uint8_t, uint8_t> rtx_to_media;  // RTX payload type -> original payload type
        // 0 = derive from the RTT/gap wait policy; explicit values inject a fixed wait.
        std::chrono::milliseconds max_wait{0};
        std::chrono::milliseconds nack_retry{0};
        int max_nacks = 10;
        size_t max_queue_packets = 512;    // bound reorder buffer memory
        size_t max_missing_packets = 1024; // bound tracked sequence gaps
        bool metrics_enabled = false;      // timestamp arrivals for gap/jitter metrics when true
        std::function<application::RecoveryTiming(int rtt_ms, int observed_gap_ms)> timing_policy;
        std::function<std::chrono::steady_clock::time_point()> now_fn;  // test-injectable clock
    };

    explicit RtpRecovery(Config config);

    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override;
    // Same as incoming() but with per-message steady-clock arrival milliseconds (same order and
    // size as messages) captured by the receive callback, not worker processing time.
    void incoming(rtc::message_vector &messages, const rtc::message_callback &send,
                  const std::vector<int64_t> &arrival_ms);
    // Preserves per-message steady-clock arrival microseconds in lockstep with released output
    // messages (across reordering, buffering, RTX unwrapping, and RTCP pass-through).
    void incoming(rtc::message_vector &messages, const rtc::message_callback &send,
                  const std::vector<int64_t> &arrival_ms, std::vector<int64_t> &arrival_us);
    // Timer/watchdog path for media silence: retries NACKs, expires missing gaps and requests
    // a keyframe without new incoming packets. now_ms is steady-clock milliseconds.
    void tick(int64_t now_ms, const rtc::message_callback &send);
    void tick(int64_t now_ms);  // uses the callback captured from the media chain
    // Absolute steady-clock ms deadline for the next watchdog action, or -1 when idle/paused.
    int64_t next_deadline_ms(int64_t now_ms) const;
    // Wakes the Stream timer thread when a missing gap is first tracked; callback must not block.
    void on_watchdog_needed(std::function<void()> cb);

    const RecoveryStats &stats() const { return stats_; }
    // Called (from the network thread) when a packet was given up on.
    void on_loss(std::function<void()> cb) { on_loss_ = std::move(cb); }

    // Metrics are zero-cost when disabled: no estimator work or timestamp conversion in incoming().
    void set_metrics_enabled(bool enabled, int64_t now_ms);
    bool metrics_enabled() const;
    // Paused/background: drop media without NACK/PLI/recovery work and reset ordering state so
    // resuming starts cleanly from the next sequence number.
    void set_paused(bool paused, int64_t now_ms);
    bool paused() const;
    // Network RTT sample (ms) used by the wait policy; -1 = unknown.
    void set_rtt_ms(int rtt_ms) { rtt_ms_.store(rtt_ms); }
    RecoveryCounters counters_snapshot() const;
    // Snapshot under lock for the HUD/transport; does not reset the estimator window.
    RecoverySnapshot snapshot(int64_t now_ms);
    // Closes the fixed metrics window and returns its deltas for per-second diagnostics.
    WindowMetrics take_window_metrics(int64_t now_ms);

private:
    struct Missing {
        std::chrono::steady_clock::time_point first, last_nack;
        int nacks = 0;
    };
    struct BufferedPacket {
        rtc::message_ptr message;
        int64_t arrival_us = 0;
    };

    using Clock = std::chrono::steady_clock;

    template <typename T>
    class RingTable {
    public:
        static constexpr size_t kCapacity = 4096;
        T *find(int64_t key) {
            Slot &slot = slots_[static_cast<uint64_t>(key) & (kCapacity - 1)];
            return slot.occupied && slot.key == key ? &slot.value : nullptr;
        }
        const T *find(int64_t key) const {
            const Slot &slot = slots_[static_cast<uint64_t>(key) & (kCapacity - 1)];
            return slot.occupied && slot.key == key ? &slot.value : nullptr;
        }
        bool insert(int64_t key, T value) {
            Slot &slot = slots_[static_cast<uint64_t>(key) & (kCapacity - 1)];
            if (slot.occupied) return false;
            slot.key = key;
            slot.value = std::move(value);
            slot.occupied = true;
            ++size_;
            return true;
        }
        bool erase(int64_t key) {
            Slot &slot = slots_[static_cast<uint64_t>(key) & (kCapacity - 1)];
            if (!slot.occupied || slot.key != key) return false;
            slot.value = T{};
            slot.occupied = false;
            --size_;
            return true;
        }
        void clear() {
            if (size_ == 0) return;
            for (Slot &slot : slots_) {
                slot.value = T{};
                slot.occupied = false;
            }
            size_ = 0;
        }
        size_t size() const { return size_; }
        bool empty() const { return size_ == 0; }
        template <typename Fn>
        void for_each(Fn &&fn) {
            if (size_ == 0) return;
            // Snapshot count: callbacks may erase visited slots, decreasing size_ during the scan.
            size_t remaining = size_;
            for (Slot &slot : slots_) {
                if (!slot.occupied) continue;
                fn(slot.key, slot.value);
                if (--remaining == 0) return;
            }
        }
        template <typename Fn>
        void for_each(Fn &&fn) const {
            if (size_ == 0) return;
            size_t remaining = size_;
            for (const Slot &slot : slots_) {
                if (!slot.occupied) continue;
                fn(slot.key, slot.value);
                if (--remaining == 0) return;
            }
        }
        int64_t first_key() const {
            if (size_ == 0) return std::numeric_limits<int64_t>::max();
            int64_t first = std::numeric_limits<int64_t>::max();
            size_t seen = 0;
            for (const Slot &slot : slots_) {
                if (!slot.occupied) continue;
                if (slot.key < first) first = slot.key;
                if (++seen == size_) break;
            }
            return first;
        }
    private:
        struct Slot {
            int64_t key = 0;
            T value{};
            bool occupied = false;
        };
        std::array<Slot, kCapacity> slots_{};
        size_t size_ = 0;
    };

    void incoming_impl(rtc::message_vector &messages, const rtc::message_callback &send,
                       const std::vector<int64_t> *arrival_ms, std::vector<int64_t> *arrival_us);
    int64_t unwrap(uint16_t seq);
    rtc::message_ptr unwrap_rtx(const rtc::message_ptr &msg, uint8_t media_pt);
    void send_nack(const std::vector<int64_t> &seqs, const rtc::message_callback &send);
    void send_pli(const rtc::message_callback &send, Clock::time_point now);
    application::RecoveryTiming timing() const;
    void retry_nacks_locked(Clock::time_point now, const application::RecoveryTiming &wait,
                            std::vector<int64_t> &to_nack);
    bool release_in_order_locked(Clock::time_point now, const application::RecoveryTiming &wait,
                                 rtc::message_vector &out, std::vector<int64_t> *out_arrival_us);
    void tick_locked(int64_t now_ms, const rtc::message_callback &send);
    enum class HoldEnd : uint8_t { Recovered, WaitExpired, NackExhausted, MemoryBound, Overdue };
    void start_hold_locked(int64_t seq, Clock::time_point first);
    void finish_hold_locked(Clock::time_point now, HoldEnd end);
    void expire_gap_hold_locked(int64_t seq, const Missing &missing, Clock::time_point now,
                                const application::RecoveryTiming &wait, bool over_memory);
    void cancel_hold_locked();
    static HoldEnd hold_end_reason(const Missing &missing, const application::RecoveryTiming &wait,
                                   bool over_memory);

    Config config_;
    mutable std::mutex mutex_;
    bool started_ = false;
    int64_t next_ = 0, highest_ = -1;
    uint32_t media_ssrc_ = 0;
    RingTable<BufferedPacket> buffer_;
    RingTable<Missing> missing_;
    Clock::time_point last_pli_{};
    RecoveryStats stats_;
    std::function<void()> on_loss_;
    std::function<void()> watchdog_wake_;
    rtc::message_callback watchdog_send_;
    double test_drop_percent_ = 0;

    bool metrics_enabled_ = false;  // guarded by mutex_
    bool paused_ = false;           // guarded by mutex_
    std::atomic<int> rtt_ms_{-1};
    application::StreamMetricsEstimator metrics_;
    RecoveryHoldStats hold_stats_;
    bool hold_active_ = false;
    int64_t hold_seq_ = 0;
    Clock::time_point hold_start_{};
};

}  // namespace xs
