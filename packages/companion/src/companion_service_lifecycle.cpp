#include "posix_companion_service_impl.hpp"

#include <arpa/inet.h>
#include <sys/socket.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#include "companion_lan_addrs.hpp"

namespace xs::companion {

PosixCompanionService::Impl::Impl(ports::StoragePort &storage, ports::ClockPort &clock)
    : clock_(clock), store_(storage), crypto_(openssl_crypto_ops()) {
    load_persisted_state_locked();
}

PosixCompanionService::Impl::~Impl() {
    stop_controller_sender(true);
    stop();
    {
        std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
        (void)controller_bind_.clear(crypto_);
        worker_controller_cb_ = {};
    }
    std::lock_guard<std::mutex> lock(state_mutex_);
    for (auto &tv : tvs_) cleanse_string(crypto_, tv.shared_secret_hex);
    tvs_.clear();
    receiver_state_.wipe_all(crypto_);
}

void PosixCompanionService::Impl::ensure_local_id_locked() {
    if (!is_valid_id(local_id_)) {
        local_id_ = generate_random_hex(crypto_, kIdHexLen / 2);
    }
}

void PosixCompanionService::Impl::load_persisted_state_locked() {
    bool valid = false;
    CompanionStoreData data = store_.load(&valid);
    if (valid) {
        if (is_valid_id(data.local_id)) local_id_ = data.local_id;
        receiver_state_.load_store_data(data);
        tvs_ = std::move(data.tvs);
    }
    cleanse_store_data(data);
    ensure_local_id_locked();
    receiver_state_.configure(local_id_, config_.tv_label, config_.capabilities);
}

// Serializes disk persistence without holding state_mutex_ across open/write/fsync/rename.
bool PosixCompanionService::Impl::persist_current_state() {
    std::lock_guard<std::mutex> store_lock(store_mutex_);
    CompanionStoreData data;
    {
        std::lock_guard<std::mutex> state_lock(state_mutex_);
        ensure_local_id_locked();
        data = receiver_state_.export_store_data();
        data.local_id = local_id_;
        data.tvs = tvs_;
    }
    const bool ok = store_.save(data);
    cleanse_store_data(data);
    return ok;
}

std::string PosixCompanionService::Impl::display_host_locked() const {
    if (!config_.bind_host.empty() && is_valid_ipv4(config_.bind_host)) {
        return config_.bind_host;
    }
    return cached_lan_ipv4_;
}

// Probes primary LAN IPv4 outside state_mutex_ with a bounded cache TTL.
void PosixCompanionService::Impl::refresh_cached_lan_ipv4(bool force) {
    const int64_t now = detail::steady_now_ms();
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!config_.bind_host.empty() && is_valid_ipv4(config_.bind_host)) {
            cached_lan_ipv4_ = config_.bind_host;
            cached_lan_ipv4_at_ms_ = now;
            return;
        }
        if (!force && !cached_lan_ipv4_.empty() &&
            now - cached_lan_ipv4_at_ms_ < detail::kLanIpCacheTtlMs) {
            return;
        }
    }
    std::string detected = select_primary_lan_ipv4();
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        cached_lan_ipv4_ = std::move(detected);
        cached_lan_ipv4_at_ms_ = detail::steady_now_ms();
    }
}

void PosixCompanionService::Impl::wake_worker() {
    if (wake_fd_ < 0) return;
    const uint8_t b = 1;
    (void)::sendto(wake_fd_, &b, 1, detail::send_flags(),
                   reinterpret_cast<const sockaddr *>(&wake_addr_), sizeof(wake_addr_));
}

void PosixCompanionService::Impl::drain_wake_socket() {
    if (wake_fd_ < 0) return;
    uint8_t buf[64];
    while (::recvfrom(wake_fd_, buf, sizeof(buf), 0, nullptr, nullptr) > 0) {
    }
}

void PosixCompanionService::Impl::invoke_wake_callback() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(wake_cb_mutex_);
        cb = wake_cb_;
        if (!cb) return;
        ++wake_cb_inflight_;
    }
    try {
        cb();
    } catch (...) {
    }
    {
        std::lock_guard<std::mutex> lock(wake_cb_mutex_);
        if (--wake_cb_inflight_ == 0) wake_cb_done_.notify_all();
    }
}

void PosixCompanionService::Impl::set_wake_callback(std::function<void()> cb) {
    std::unique_lock<std::mutex> lock(wake_cb_mutex_);
    wake_cb_done_.wait(lock, [this] { return wake_cb_inflight_ == 0; });
    wake_cb_ = std::move(cb);
}

std::shared_ptr<PosixCompanionService::Impl::MainTask>
PosixCompanionService::Impl::enqueue_main(std::shared_ptr<MainTask> task) {
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(main_mutex_);
        if (main_queue_.size() >= detail::kMaxMainQueue) {
            task->cancel();
            return task;
        }
        main_queue_.push_back(task);
        main_pending_.store(true, std::memory_order_release);
        queued = true;
    }
    if (queued) invoke_wake_callback();
    return task;
}

void PosixCompanionService::Impl::cancel_all_main_tasks() {
    std::deque<std::shared_ptr<MainTask>> pending;
    {
        std::lock_guard<std::mutex> lock(main_mutex_);
        pending.swap(main_queue_);
        main_pending_.store(false, std::memory_order_release);
    }
    for (auto &task : pending) task->cancel();
}

void PosixCompanionService::Impl::poll_main() {
    if (!main_pending_.load(std::memory_order_acquire)) return;
    std::deque<std::shared_ptr<MainTask>> batch;
    {
        std::lock_guard<std::mutex> lock(main_mutex_);
        batch.swap(main_queue_);
        main_pending_.store(false, std::memory_order_release);
    }
    ports::CompanionReceiverHandler handler_copy;
    std::string tv_id_copy;
    std::string tv_label_copy;
    uint32_t caps_copy = caps::kController;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        handler_copy = handler_;
        tv_id_copy = receiver_state_.tv_id();
        tv_label_copy = receiver_state_.label();
        caps_copy = receiver_state_.capabilities();
    }
    for (auto &task : batch) {
        try {
            switch (task->kind) {
                case MainTask::Kind::Status: {
                    TvStatusSnapshot st;
                    if (handler_copy.get_status) {
                        st = handler_copy.get_status();
                    }
                    if (!is_valid_id(st.tv_id)) st.tv_id = tv_id_copy;
                    if (st.label.empty()) st.label = tv_label_copy;
                    if (st.caps == 0) st.caps = caps_copy;
                    task->finish_status(std::move(st));
                    break;
                }
                case MainTask::Kind::PeerUnpaired:
                    if (handler_copy.on_peer_unpaired) {
                        handler_copy.on_peer_unpaired(task->device_id);
                    }
                    task->finish_void();
                    break;
                case MainTask::Kind::StateChanged:
                    if (handler_copy.on_state_changed) {
                        handler_copy.on_state_changed();
                    }
                    task->finish_void();
                    break;
                case MainTask::Kind::CheckApprovalEligible: {
                    ApprovalEligibility elig;
                    if (handler_copy.check_approval_eligible) {
                        elig = handler_copy.check_approval_eligible();
                    } else if (handler_copy.get_status) {
                        const TvStatusSnapshot st = handler_copy.get_status();
                        elig.receiver_enabled = true;
                        elig.signed_in = st.signed_in;
                        elig.tv_busy = st.busy || st.active_session;
                    }
                    task->finish_approval_elig(elig);
                    break;
                }
                case MainTask::Kind::IncomingPairRequest:
                    if (handler_copy.on_incoming_pair_request) {
                        handler_copy.on_incoming_pair_request(task->approval_prompt);
                    }
                    task->finish_void();
                    break;
                case MainTask::Kind::PairRequestClosed:
                    if (handler_copy.on_pair_request_closed) {
                        handler_copy.on_pair_request_closed(task->request_id);
                    }
                    task->finish_void();
                    break;
                case MainTask::Kind::ControllerBindCheck: {
                    ControllerBindEligibility elig;
                    if (handler_copy.check_controller_bind_eligible) {
                        elig = handler_copy.check_controller_bind_eligible();
                    } else if (handler_copy.get_status) {
                        const TvStatusSnapshot st = handler_copy.get_status();
                        elig.receiver_enabled = true;
                        elig.signed_in = st.signed_in;
                        elig.has_free_slot = true;
                    }
                    task->finish_controller_elig(elig);
                    break;
                }
                case MainTask::Kind::ControllerPresenceChanged:
                    if (handler_copy.on_controller_presence_changed) {
                        handler_copy.on_controller_presence_changed(task->controller_connected,
                                                                    task->controller_label);
                    }
                    task->finish_void();
                    break;
            }
        } catch (...) {
            task->cancel();
        }
    }
}

void PosixCompanionService::Impl::notify_active_wait_task() {
    std::shared_ptr<MainTask> task;
    {
        std::lock_guard<std::mutex> lock(active_wait_mutex_);
        task = active_wait_task_.lock();
    }
    if (task) {
        {
            std::lock_guard<std::mutex> tlock(task->mutex);
        }
        task->cv.notify_all();
    }
}

// Waits on a main-thread task while still servicing controller control ops promptly so main-
// thread unpair_peer() / set_controller_input_callback() / wipe_all() never stall 1500 ms.
bool PosixCompanionService::Impl::wait_for_main_task(const std::shared_ptr<MainTask> &task,
                                                     int timeout_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeout_ms));
    {
        std::lock_guard<std::mutex> lock(active_wait_mutex_);
        active_wait_task_ = task;
    }
    bool ok = false;
    while (true) {
        if (ctrl_op_pending_.exchange(false, std::memory_order_acq_rel)) {
            service_controller_control_ops();
        }
        std::unique_lock<std::mutex> lock(task->mutex);
        if (task->completed) {
            ok = !task->cancelled;
            break;
        }
        if (stopping_.load(std::memory_order_acquire) ||
            paused_.load(std::memory_order_acquire)) {
            break;
        }
        if (ctrl_op_pending_.load(std::memory_order_acquire)) {
            continue;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        const auto remain =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        task->cv.wait_for(lock, std::min(remain, std::chrono::milliseconds(25)));
    }
    {
        std::lock_guard<std::mutex> lock(active_wait_mutex_);
        active_wait_task_.reset();
    }
    return ok;
}

bool PosixCompanionService::Impl::start_receiver(const ports::CompanionConfig &config,
                                                 ports::CompanionReceiverHandler handler,
                                                 std::string *error) {
    if (running_.load(std::memory_order_acquire)) stop();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        config_ = config;
        if (config_.client_idle_timeout_ms <= 0) {
            config_.client_idle_timeout_ms = kClientIdleTimeoutMs;
        }
        if (config_.main_dispatch_timeout_ms <= 0) {
            config_.main_dispatch_timeout_ms = 1500;
        }
        handler_ = std::move(handler);
        ensure_local_id_locked();
        receiver_state_.configure(local_id_, config_.tv_label, config_.capabilities);
    }

    resume_udp_port_ = 0;
    resume_tcp_port_ = 0;
    bound_udp_port_.store(0, std::memory_order_release);
    bound_tcp_port_.store(0, std::memory_order_release);
    refresh_cached_lan_ipv4(true);

    // Internal socket-only wake channel (127.0.0.1:0 UDP; compatible with Tizen SOCKFS poll).
    uint16_t wake_port = 0;
    if (!detail::bind_udp_socket("127.0.0.1", 0, false, wake_fd_, wake_port, error)) {
        return false;
    }
    wake_addr_ = {};
    wake_addr_.sin_family = AF_INET;
    wake_addr_.sin_port = htons(wake_port);
    ::inet_pton(AF_INET, "127.0.0.1", &wake_addr_.sin_addr);

    if (!open_listener_sockets(error)) {
        ::close(wake_fd_);
        wake_fd_ = -1;
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(pause_mutex_);
        pause_requested_ = false;
        pause_applied_ = false;
    }
    paused_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
        worker_active_ = true;
    }

    try {
        worker_ = std::thread([this] { worker_loop(); });
    } catch (const std::exception &e) {
        {
            std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
            worker_active_ = false;
        }
        ctrl_op_cv_.notify_all();
        running_.store(false, std::memory_order_release);
        std::vector<TcpClient> empty;
        close_listener_sockets(empty);
        ::close(wake_fd_);
        wake_fd_ = -1;
        if (error) *error = std::string("companion worker thread: ") + e.what();
        return false;
    }
    return true;
}

void PosixCompanionService::Impl::stop() {
    const bool was_running = running_.exchange(false, std::memory_order_acq_rel);
    stopping_.store(true, std::memory_order_release);
    cancel_all_main_tasks();
    {
        std::lock_guard<std::mutex> lock(pause_mutex_);
    }
    pause_cv_.notify_all();
    if (was_running) wake_worker();
    if (worker_.joinable()) worker_.join();
    if (persist_pending_.exchange(false, std::memory_order_acq_rel)) {
        persist_current_state();
    }

    std::vector<TcpClient> empty;
    close_listener_sockets(empty);
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
        wake_fd_ = -1;
    }
    cancel_all_main_tasks();
    paused_.store(false, std::memory_order_release);
    bound_tcp_port_.store(0, std::memory_order_release);
    bound_udp_port_.store(0, std::memory_order_release);
}

void PosixCompanionService::Impl::set_paused(bool want_paused) {
    if (want_paused) {
        close_pairing();
        cancel_pending_approval();
    }
    if (!running_.load(std::memory_order_acquire)) {
        paused_.store(want_paused, std::memory_order_release);
        return;
    }
    if (want_paused) {
        paused_.store(true, std::memory_order_release);
        cancel_all_main_tasks();
    }
    std::unique_lock<std::mutex> lock(pause_mutex_);
    pause_requested_ = want_paused;
    paused_.store(want_paused, std::memory_order_release);
    wake_worker();
    pause_cv_.wait(lock, [this, want_paused] {
        return stopping_.load(std::memory_order_acquire) ||
               !running_.load(std::memory_order_acquire) ||
               pause_applied_ == want_paused;
    });
}

PairingSessionInfo PosixCompanionService::Impl::open_pairing(bool rotate) {
    refresh_cached_lan_ipv4(true);
    std::lock_guard<std::mutex> lock(state_mutex_);
    ensure_local_id_locked();
    receiver_state_.configure(local_id_, config_.tv_label, config_.capabilities);
    const std::string host = display_host_locked();
    const uint16_t port = bound_tcp_port_.load(std::memory_order_acquire);
    return receiver_state_.open_pairing(crypto_, clock_.monotonic_ms(), host, port, rotate);
}

void PosixCompanionService::Impl::close_pairing() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    receiver_state_.close_pairing(crypto_);
}

PairingSessionInfo PosixCompanionService::Impl::pairing_info() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const std::string host = display_host_locked();
    const uint16_t port = bound_tcp_port_.load(std::memory_order_acquire);
    return receiver_state_.pairing_info(clock_.monotonic_ms(), host, port);
}

ApprovalPromptInfo PosixCompanionService::Impl::pending_approval_info() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return receiver_state_.pending_approval_info(clock_.monotonic_ms());
}

bool PosixCompanionService::Impl::approve_pair_request(const std::string &request_id) {
    ApprovalDecisionResult res;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        res = receiver_state_.approve_pending_approval(
            crypto_, request_id, clock_.monotonic_ms(),
            static_cast<int64_t>(clock_.unix_seconds()));
    }
    if (res.store_dirty) {
        // Defer disk persistence onto the companion worker so UI Allow never blocks on I/O.
        if (running_.load(std::memory_order_acquire)) {
            persist_pending_.store(true, std::memory_order_release);
            wake_worker();
        } else {
            persist_current_state();
        }
    }
    return res.ok;
}

bool PosixCompanionService::Impl::decline_pair_request(const std::string &request_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return receiver_state_.decline_pending_approval(crypto_, request_id, clock_.monotonic_ms());
}

void PosixCompanionService::Impl::cancel_pending_approval() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    (void)receiver_state_.cancel_pending_approval(crypto_, clock_.monotonic_ms());
}

std::vector<PairedPeer> PosixCompanionService::Impl::paired_peers() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return receiver_state_.paired_peers();
}

std::vector<PairedTv> PosixCompanionService::Impl::paired_tvs() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return tvs_;
}

bool PosixCompanionService::Impl::unpair_peer(const std::string &device_id) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!receiver_state_.unpair_peer(crypto_, device_id)) return false;
    }
    request_controller_unbind_sync(false, device_id);
    persist_current_state();
    return true;
}

bool PosixCompanionService::Impl::forget_tv(const std::string &tv_id) {
    stop_controller_sender_if_target(tv_id, true);
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        for (auto it = tvs_.begin(); it != tvs_.end(); ++it) {
            if (it->tv_id == tv_id) {
                cleanse_string(crypto_, it->shared_secret_hex);
                tvs_.erase(it);
                removed = true;
                break;
            }
        }
    }
    if (removed) persist_current_state();
    return removed;
}

void PosixCompanionService::Impl::wipe_all() {
    stop_controller_sender(true);
    cancel_all_main_tasks();
    request_controller_unbind_sync(true);
    {
        std::lock_guard<std::mutex> store_lock(store_mutex_);
        persist_pending_.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto &tv : tvs_) cleanse_string(crypto_, tv.shared_secret_hex);
            tvs_.clear();
            const std::string next_id = generate_random_hex(crypto_, kIdHexLen / 2);
            if (is_valid_id(next_id)) local_id_ = next_id;
            receiver_state_.wipe_all(crypto_, local_id_);
        }
        store_.wipe();
    }
    auto note = std::make_shared<MainTask>();
    note->kind = MainTask::Kind::StateChanged;
    enqueue_main(std::move(note));
}

}  // namespace xs::companion
