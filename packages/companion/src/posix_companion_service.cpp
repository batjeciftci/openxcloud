#include "posix_companion_service_impl.hpp"

#include <utility>

namespace xs::companion {

PosixCompanionService::PosixCompanionService(ports::StoragePort &storage, ports::ClockPort &clock)
    : impl_(std::make_unique<Impl>(storage, clock)) {}

PosixCompanionService::~PosixCompanionService() = default;

bool PosixCompanionService::start_receiver(const ports::CompanionConfig &config,
                                           ports::CompanionReceiverHandler handler,
                                           std::string *error) {
    return impl_->start_receiver(config, std::move(handler), error);
}

void PosixCompanionService::stop() { impl_->stop(); }

bool PosixCompanionService::running() const { return impl_->running_.load(std::memory_order_acquire); }

void PosixCompanionService::set_paused(bool paused) { impl_->set_paused(paused); }

bool PosixCompanionService::paused() const { return impl_->paused_.load(std::memory_order_acquire); }

uint16_t PosixCompanionService::bound_tcp_port() const {
    return impl_->bound_tcp_port_.load(std::memory_order_acquire);
}

uint16_t PosixCompanionService::bound_udp_port() const {
    return impl_->bound_udp_port_.load(std::memory_order_acquire);
}

void PosixCompanionService::set_wake_callback(std::function<void()> cb) {
    impl_->set_wake_callback(std::move(cb));
}

void PosixCompanionService::poll_main() { impl_->poll_main(); }

PairingSessionInfo PosixCompanionService::open_pairing(bool rotate) {
    return impl_->open_pairing(rotate);
}

void PosixCompanionService::close_pairing() { impl_->close_pairing(); }

PairingSessionInfo PosixCompanionService::pairing_info() const { return impl_->pairing_info(); }

ApprovalPromptInfo PosixCompanionService::pending_approval_info() const {
    return impl_->pending_approval_info();
}

bool PosixCompanionService::approve_pair_request(const std::string &request_id) {
    return impl_->approve_pair_request(request_id);
}

bool PosixCompanionService::decline_pair_request(const std::string &request_id) {
    return impl_->decline_pair_request(request_id);
}

void PosixCompanionService::cancel_pending_approval() { impl_->cancel_pending_approval(); }

std::vector<PairedPeer> PosixCompanionService::paired_peers() const { return impl_->paired_peers(); }

std::vector<PairedTv> PosixCompanionService::paired_tvs() const { return impl_->paired_tvs(); }

bool PosixCompanionService::unpair_peer(const std::string &device_id) {
    return impl_->unpair_peer(device_id);
}

bool PosixCompanionService::forget_tv(const std::string &tv_id) { return impl_->forget_tv(tv_id); }

void PosixCompanionService::wipe_all() { impl_->wipe_all(); }

std::vector<DiscoveredTv> PosixCompanionService::discover_tvs(
    int timeout_ms, const std::string &target_host, uint16_t target_udp_port,
    ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->discover_tvs(timeout_ms, target_host, target_udp_port, cancelled);
#else
    (void)timeout_ms;
    (void)target_host;
    (void)target_udp_port;
    (void)cancelled;
    return {};
#endif
}

Result<PairedTv> PosixCompanionService::pair_with_tv(
    const std::string &host, uint16_t tcp_port, const std::string &pin,
    const std::string &expected_fp, const std::string &device_label, int timeout_ms,
    ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->pair_with_tv(host, tcp_port, pin, expected_fp, device_label, timeout_ms,
                               cancelled);
#else
    (void)host;
    (void)tcp_port;
    (void)pin;
    (void)expected_fp;
    (void)device_label;
    (void)timeout_ms;
    (void)cancelled;
    return Result<PairedTv>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<PairedTv> PosixCompanionService::request_pair_approval(
    const std::string &host, uint16_t tcp_port, const std::string &device_label,
    ports::CompanionPort::ApprovalPendingCallback on_pending, int timeout_ms,
    ports::CompanionPort::CancelCheck cancelled,
    ports::CompanionPort::CancelCheck fast_shutdown) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->request_pair_approval(host, tcp_port, device_label, on_pending, timeout_ms,
                                        cancelled, fast_shutdown);
#else
    (void)host;
    (void)tcp_port;
    (void)device_label;
    (void)on_pending;
    (void)timeout_ms;
    (void)cancelled;
    (void)fast_shutdown;
    return Result<PairedTv>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<TvStatusSnapshot> PosixCompanionService::query_status(
    const std::string &tv_id, int timeout_ms, ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->query_status(tv_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<TvStatusSnapshot>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<void> PosixCompanionService::send_unpair(const std::string &tv_id, int timeout_ms,
                                                ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->send_unpair(tv_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<void>::failure({"unsupported", "companion.unsupported"});
#endif
}

void PosixCompanionService::set_controller_input_callback(
    ports::CompanionPort::ControllerInputCallback cb) {
    impl_->set_controller_input_callback(std::move(cb));
}

Result<ControllerBindReply> PosixCompanionService::bind_controller(
    const std::string &tv_id, int timeout_ms, ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->bind_controller(tv_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<ControllerBindReply>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<void> PosixCompanionService::unbind_controller(
    const std::string &tv_id, uint32_t bind_id, int timeout_ms,
    ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->unbind_controller(tv_id, bind_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)bind_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<void>::failure({"unsupported", "companion.unsupported"});
#endif
}

bool PosixCompanionService::start_controller_sender(const std::string &tv_id,
                                                    const ControllerBindReply &bind) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->start_controller_sender(tv_id, bind);
#else
    (void)tv_id;
    (void)bind;
    return false;
#endif
}

void PosixCompanionService::update_controller_input(const GamepadState &state) {
#if XC_ENABLE_COMPANION_SENDER
    impl_->update_controller_input(state);
#else
    (void)state;
#endif
}

void PosixCompanionService::stop_controller_sender(bool send_fast_unbind) {
    impl_->stop_controller_sender(send_fast_unbind);
}

bool PosixCompanionService::controller_sender_active() const {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->sender_active_.load(std::memory_order_acquire);
#else
    return false;
#endif
}

}  // namespace xs::companion
