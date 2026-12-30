#include "rtp_receive_pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#if defined(__ANDROID__)
#include <cerrno>
#include <sys/resource.h>
#endif

#include "stream_clock.hpp"
#include "ports/log_port.hpp"

namespace xs {

int64_t RtpReceivePipeline::now_us() const {
    if (config_.now_us_fn) return config_.now_us_fn();
    if (config_.now_ms_fn) return config_.now_ms_fn() * 1000;
    return stream_detail::steady_us();
}

RtpReceivePipeline::RtpReceivePipeline(Config config)
    : config_(std::move(config)), depacketizer_(config_.depacketizer) {
    if (config_.max_batch_packets == 0) config_.max_batch_packets = 1;
    paused_.store(config_.start_paused, std::memory_order_release);
    thread_ = std::thread([this] { worker_loop(); });
}

RtpReceivePipeline::~RtpReceivePipeline() { stop(); }

void RtpReceivePipeline::incoming(rtc::message_vector &messages, const rtc::message_callback &send) {
    if (messages.empty()) return;
    size_t dropped_count = 0;
    size_t dropped_bytes_count = 0;
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!send_ && send) send_ = send;
        if (stopping_.load(std::memory_order_acquire) || paused_.load(std::memory_order_acquire)) {
            for (const auto &message : messages)
                if (message) dropped_bytes_count += message->size();
            dropped_count = messages.size();
            messages.clear();
        } else {
            for (auto &message : messages) {
                const int64_t arrival_us = now_us();
                if (!message) continue;
                const size_t bytes = message->size();
                const bool over_count = config_.max_queued_packets > 0 &&
                                        pending_.size() >= config_.max_queued_packets;
                const bool over_bytes = config_.max_queued_bytes > 0 &&
                                        (pending_bytes_ >= config_.max_queued_bytes ||
                                         bytes > config_.max_queued_bytes - pending_bytes_);
                if (over_count || over_bytes) {
                    dropped_count++;
                    dropped_bytes_count += bytes;
                    continue;
                }
                pending_.push_back(QueuedPacket{std::move(message), arrival_us});
                pending_bytes_ += bytes;
                added = true;
            }
            messages.clear();
        }
    }
    if (dropped_count != 0) dropped_packets_.fetch_add(dropped_count, std::memory_order_relaxed);
    if (dropped_bytes_count != 0) dropped_bytes_.fetch_add(dropped_bytes_count, std::memory_order_relaxed);
    if (added) queue_cv_.notify_one();
}

void RtpReceivePipeline::media(const rtc::Description::Media &desc) {
    std::lock_guard<std::mutex> lock(chain_mutex_);
    desc_ = desc;
    if (config_.recovery) config_.recovery->media(desc);
    if (config_.rtcp) config_.rtcp->media(desc);
    if (depacketizer_) depacketizer_->media(desc);
}

bool RtpReceivePipeline::requestKeyframe(const std::vector<rtc::SSRC> &targetSSRCs, bool retransmit,
                                         const rtc::message_callback &send) {
    if (stopping_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(chain_mutex_);
    if (!config_.rtcp || stopping_.load(std::memory_order_acquire)) return false;
    return config_.rtcp->requestKeyframe(targetSSRCs, retransmit, send);
}

bool RtpReceivePipeline::requestBitrate(unsigned int bitrate, const rtc::message_callback &send) {
    if (stopping_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(chain_mutex_);
    if (!config_.rtcp || stopping_.load(std::memory_order_acquire)) return false;
    return config_.rtcp->requestBitrate(bitrate, send);
}

void RtpReceivePipeline::set_paused(bool paused, int64_t now_ms) {
    std::lock_guard<std::mutex> pause_lock(pause_mutex_);
    if (!paused) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (!paused_.load(std::memory_order_acquire)) return;
        }
        if (config_.recovery) config_.recovery->set_paused(false, now_ms);
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            paused_.store(false, std::memory_order_release);
        }
        queue_cv_.notify_all();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (paused_.load(std::memory_order_acquire)) return;
        paused_.store(true, std::memory_order_release);
        epoch_.fetch_add(1, std::memory_order_acq_rel);
        const size_t cleared = pending_.size();
        size_t cleared_bytes = pending_bytes_;
        pending_.clear();
        pending_bytes_ = 0;
        reset_pending_ = true;
        if (cleared != 0) dropped_packets_.fetch_add(cleared, std::memory_order_relaxed);
        if (cleared_bytes != 0) dropped_bytes_.fetch_add(cleared_bytes, std::memory_order_relaxed);
    }
    if (config_.recovery) config_.recovery->set_paused(true, now_ms);
    queue_cv_.notify_all();
}

void RtpReceivePipeline::stop() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!stopping_.load(std::memory_order_acquire)) {
            stopping_.store(true, std::memory_order_release);
            const size_t cleared = pending_.size();
            const size_t cleared_bytes = pending_bytes_;
            pending_.clear();
            pending_bytes_ = 0;
            if (cleared != 0) dropped_packets_.fetch_add(cleared, std::memory_order_relaxed);
            if (cleared_bytes != 0) dropped_bytes_.fetch_add(cleared_bytes, std::memory_order_relaxed);
        }
    }
    queue_cv_.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
}

void RtpReceivePipeline::reset_depacketizer_locked() {
    if (!config_.make_depacketizer) return;
    auto fresh = config_.make_depacketizer();
    if (!fresh) return;
    if (desc_) fresh->media(*desc_);
    depacketizer_ = std::move(fresh);
    resets_.fetch_add(1, std::memory_order_relaxed);
}

void RtpReceivePipeline::process_messages_locked(rtc::message_vector &messages,
                                                 const rtc::message_callback &send,
                                                 const std::vector<int64_t> &arrival_ms,
                                                 std::vector<int64_t> &arrival_us,
                                                 std::vector<OutFrame> &frames) {
    try {
        if (config_.recovery)
            config_.recovery->incoming(messages, send, arrival_ms, arrival_us);
        if (config_.rtcp && !messages.empty())
            config_.rtcp->incoming(messages, send, arrival_us.data(), arrival_us.size(), now_us());
        if (depacketizer_ && !messages.empty()) depacketizer_->incoming(messages, send);
    } catch (const std::exception &e) {
        LOGW("rtp", "Incoming media chain failed: %s", e.what());
        messages.clear();
        return;
    }
    for (auto &message : messages) {
        if (!message || !message->frameInfo) continue;
        frames.push_back(OutFrame{std::move(*message), std::move(*message->frameInfo)});
    }
}

void RtpReceivePipeline::worker_loop() {
#if defined(__ANDROID__)
    errno = 0;
    if (::setpriority(PRIO_PROCESS, 0, -6) != 0 && errno != EACCES && errno != EPERM) {
        LOGD("rtp", "setpriority(rtp_receive, -6) failed: errno=%d", errno);
    }
#endif
    for (;;) {
        rtc::message_vector batch;
        std::vector<int64_t> batch_arrivals_ms;
        std::vector<int64_t> batch_arrivals_us;
        rtc::message_callback send;
        uint64_t batch_epoch = 0;
        size_t batch_bytes = 0;
        bool reset = false;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this] {
                return stopping_.load(std::memory_order_acquire) ||
                       (!paused_.load(std::memory_order_acquire) && !pending_.empty());
            });
            if (stopping_.load(std::memory_order_acquire)) break;
            if (paused_.load(std::memory_order_acquire) || pending_.empty()) continue;
            send = send_;
            batch_epoch = epoch_.load(std::memory_order_acquire);
            reset = reset_pending_;
            reset_pending_ = false;
            const size_t want = std::min(pending_.size(), config_.max_batch_packets);
            batch.reserve(want);
            batch_arrivals_ms.reserve(want);
            batch_arrivals_us.reserve(want);
            while (batch.size() < want) {
                QueuedPacket packet = std::move(pending_.front());
                pending_.pop_front();
                const size_t bytes = packet.message ? packet.message->size() : 0;
                pending_bytes_ = bytes > pending_bytes_ ? 0 : pending_bytes_ - bytes;
                batch_bytes += bytes;
                batch.push_back(std::move(packet.message));
                batch_arrivals_ms.push_back(packet.arrival_us / 1000);
                batch_arrivals_us.push_back(packet.arrival_us);
            }
        }

        std::vector<OutFrame> frames;
        {
            std::lock_guard<std::mutex> lock(chain_mutex_);
            if (reset) {
                if (config_.rtcp) config_.rtcp->reset();
                reset_depacketizer_locked();
            }
            if (stopping_.load(std::memory_order_acquire) ||
                paused_.load(std::memory_order_acquire) ||
                epoch_.load(std::memory_order_acquire) != batch_epoch) {
                dropped_packets_.fetch_add(batch.size(), std::memory_order_relaxed);
                dropped_bytes_.fetch_add(batch_bytes, std::memory_order_relaxed);
                continue;
            }
            processed_packets_.fetch_add(batch.size(), std::memory_order_relaxed);
            process_messages_locked(batch, send, batch_arrivals_ms, batch_arrivals_us, frames);
        }

        if (frames.empty()) continue;
        if (stopping_.load(std::memory_order_acquire) ||
            paused_.load(std::memory_order_acquire) ||
            epoch_.load(std::memory_order_acquire) != batch_epoch)
            continue;
        for (auto &frame : frames) {
            if (stopping_.load(std::memory_order_acquire) ||
                paused_.load(std::memory_order_acquire) ||
                epoch_.load(std::memory_order_acquire) != batch_epoch)
                break;
            if (!config_.on_frame) break;
            try {
                config_.on_frame(std::move(frame.data), std::move(frame.info));
            } catch (const std::exception &e) {
                LOGW("rtp", "Frame callback failed: %s", e.what());
            }
        }
    }
}

}  // namespace xs
