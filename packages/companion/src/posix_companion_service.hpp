// Bounded POSIX UDP/TCP implementation of ports::CompanionPort.
// Single non-blocking poll() receiver worker with 127.0.0.1:0 UDP wake socket, max 4 concurrent
// TCP clients, 3s idle timeout, 4 KiB TCP / 1 KiB UDP caps and 10 replies/s discovery rate limit.
// Zero 64-bit atomics and no thread-local storage for Samsung Tizen 5.5+ compatibility.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ports/clock_port.hpp"
#include "ports/companion_port.hpp"
#include "ports/storage_port.hpp"

namespace xs::companion {

class PosixCompanionService : public ports::CompanionPort {
public:
    PosixCompanionService(ports::StoragePort &storage, ports::ClockPort &clock);
    ~PosixCompanionService() override;

    PosixCompanionService(const PosixCompanionService &) = delete;
    PosixCompanionService &operator=(const PosixCompanionService &) = delete;

    bool start_receiver(const ports::CompanionConfig &config,
                        ports::CompanionReceiverHandler handler,
                        std::string *error = nullptr) override;
    void stop() override;
    bool running() const override;
    void set_paused(bool paused) override;
    bool paused() const override;

    uint16_t bound_tcp_port() const override;
    uint16_t bound_udp_port() const override;

    void set_wake_callback(std::function<void()> cb) override;
    void poll_main() override;

    PairingSessionInfo open_pairing(bool rotate = false) override;
    void close_pairing() override;
    PairingSessionInfo pairing_info() const override;

    ApprovalPromptInfo pending_approval_info() const override;
    bool approve_pair_request(const std::string &request_id) override;
    bool decline_pair_request(const std::string &request_id) override;
    void cancel_pending_approval() override;

    std::vector<PairedPeer> paired_peers() const override;
    std::vector<PairedTv> paired_tvs() const override;
    bool unpair_peer(const std::string &device_id) override;
    bool forget_tv(const std::string &tv_id) override;
    void wipe_all() override;

    std::vector<DiscoveredTv> discover_tvs(int timeout_ms = 1500,
                                           const std::string &target_host = {},
                                           uint16_t target_udp_port = kDefaultPort,
                                           ports::CompanionPort::CancelCheck cancelled = {}) override;
    Result<PairedTv> pair_with_tv(const std::string &host, uint16_t tcp_port,
                                  const std::string &pin, const std::string &expected_fp = {},
                                  const std::string &device_label = {}, int timeout_ms = 4000,
                                  ports::CompanionPort::CancelCheck cancelled = {}) override;
    Result<PairedTv> request_pair_approval(
        const std::string &host, uint16_t tcp_port, const std::string &device_label = {},
        ports::CompanionPort::ApprovalPendingCallback on_pending = {}, int timeout_ms = 35000,
        ports::CompanionPort::CancelCheck cancelled = {},
        ports::CompanionPort::CancelCheck fast_shutdown = {}) override;
    Result<TvStatusSnapshot> query_status(
        const std::string &tv_id, int timeout_ms = 3000,
        ports::CompanionPort::CancelCheck cancelled = {}) override;
    Result<void> send_unpair(const std::string &tv_id, int timeout_ms = 3000,
                             ports::CompanionPort::CancelCheck cancelled = {}) override;

    void set_controller_input_callback(
        ports::CompanionPort::ControllerInputCallback cb) override;
    Result<ControllerBindReply> bind_controller(
        const std::string &tv_id, int timeout_ms = 3000,
        ports::CompanionPort::CancelCheck cancelled = {}) override;
    Result<void> unbind_controller(
        const std::string &tv_id, uint32_t bind_id, int timeout_ms = 1500,
        ports::CompanionPort::CancelCheck cancelled = {}) override;
    bool start_controller_sender(const std::string &tv_id,
                                 const ControllerBindReply &bind) override;
    void update_controller_input(const GamepadState &state) override;
    void stop_controller_sender(bool send_fast_unbind = true) override;
    bool controller_sender_active() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs::companion
