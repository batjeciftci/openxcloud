#include "posix_companion_service_impl.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <utility>

namespace xs::companion {

void PosixCompanionService::Impl::post_controller_presence(bool connected,
                                                           const std::string &label) {
    auto note = std::make_shared<MainTask>();
    note->kind = MainTask::Kind::ControllerPresenceChanged;
    note->controller_connected = connected;
    note->controller_label = label;
    enqueue_main(std::move(note));
}

void PosixCompanionService::Impl::tick_controller_bind_at(int64_t now_ms) {
    if (!controller_bind_.active()) return;
    const ControllerTickResult ctrl_tick = controller_bind_.tick(crypto_, now_ms);
    if (ctrl_tick.action == ControllerTickAction::DeadmanNeutralize) {
        if (worker_controller_cb_) {
            worker_controller_cb_(GamepadState{}, true, controller_bind_.device_label());
        }
    } else if (ctrl_tick.action == ControllerTickAction::AutoUnbind) {
        if (worker_controller_cb_) {
            worker_controller_cb_(GamepadState{}, false, ctrl_tick.device_label);
        }
        post_controller_presence(false, ctrl_tick.device_label);
    }
}

void PosixCompanionService::Impl::clear_active_controller_bind(bool notify_presence) {
    std::string label;
    if (controller_bind_.clear(crypto_, &label)) {
        if (worker_controller_cb_) {
            worker_controller_cb_(GamepadState{}, false, label);
        }
        if (notify_presence) {
            post_controller_presence(false, label);
        }
    }
}

void PosixCompanionService::Impl::service_controller_control_ops() {
    bool do_cb = false;
    ports::CompanionPort::ControllerInputCallback next_cb;
    bool do_unbind_all = false;
    std::vector<std::string> unbind_devices;
    uint32_t batch_seq = 0;
    {
        std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
        batch_seq = ctrl_op_req_seq_;
        do_cb = pending_cb_update_;
        if (do_cb) {
            next_cb = std::move(pending_controller_cb_);
            pending_cb_update_ = false;
        }
        do_unbind_all = pending_unbind_all_;
        pending_unbind_all_ = false;
        unbind_devices.swap(pending_unbind_devices_);
    }
    if (do_unbind_all) {
        clear_active_controller_bind(true);
    } else if (!unbind_devices.empty() && controller_bind_.active()) {
        for (const auto &dev : unbind_devices) {
            if (controller_bind_.device_id() == dev) {
                clear_active_controller_bind(true);
                break;
            }
        }
    }
    if (do_cb) {
        worker_controller_cb_ = std::move(next_cb);
    }
    {
        std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
        ctrl_op_done_seq_ = batch_seq;
    }
    ctrl_op_cv_.notify_all();
}

void PosixCompanionService::Impl::set_controller_input_callback(
    ports::CompanionPort::ControllerInputCallback cb) {
    std::unique_lock<std::mutex> lock(ctrl_op_mutex_);
    if (!worker_active_) {
        worker_controller_cb_ = std::move(cb);
        return;
    }
    pending_cb_update_ = true;
    pending_controller_cb_ = std::move(cb);
    const uint32_t target = ++ctrl_op_req_seq_;
    ctrl_op_pending_.store(true, std::memory_order_release);
    lock.unlock();
    wake_worker();
    notify_active_wait_task();
    lock.lock();
    ctrl_op_cv_.wait(lock, [this, target] {
        return !worker_active_ || ctrl_op_done_seq_ >= target;
    });
}

void PosixCompanionService::Impl::request_controller_unbind_sync(bool all,
                                                                 const std::string &device_id) {
    std::unique_lock<std::mutex> lock(ctrl_op_mutex_);
    if (!worker_active_) {
        if (all) {
            (void)controller_bind_.clear(crypto_);
        } else if (!device_id.empty() && controller_bind_.device_id() == device_id) {
            (void)controller_bind_.clear(crypto_);
        }
        return;
    }
    if (all) {
        pending_unbind_all_ = true;
    } else if (!device_id.empty()) {
        pending_unbind_devices_.push_back(device_id);
    }
    const uint32_t target = ++ctrl_op_req_seq_;
    ctrl_op_pending_.store(true, std::memory_order_release);
    lock.unlock();
    wake_worker();
    notify_active_wait_task();
    lock.lock();
    ctrl_op_cv_.wait(lock, [this, target] {
        return !worker_active_ || ctrl_op_done_seq_ >= target;
    });
}

#if XC_ENABLE_COMPANION_SENDER
void PosixCompanionService::Impl::sender_loop() {
    uint32_t tx_seq = 0;
    uint32_t last_sent_rev = 0;
    int64_t last_send_ms = 0;
    std::array<uint8_t, kControllerPacketBytes> pkt_buf{};

    auto send_packet = [&](const GamepadState &state, uint8_t flags) {
        ControllerInputPacket pkt;
        pkt.version = kControllerWireVersion;
        pkt.flags = flags;
        pkt.reserved = 0;
        pkt.bind_id = sender_bind_id_;
        pkt.seq = ++tx_seq;
        pkt.state = state;
        if (pack_controller_packet(crypto_, sender_key_, pkt, pkt_buf)) {
            (void)::sendto(sender_udp_fd_, pkt_buf.data(), pkt_buf.size(), detail::send_flags(),
                           reinterpret_cast<const sockaddr *>(&sender_target_addr_),
                           sizeof(sender_target_addr_));
        }
    };

    while (!sender_stopping_.load(std::memory_order_acquire)) {
        GamepadState current{};
        bool present = false;
        uint32_t rev = 0;
        tx_pad_.load(current, present, rev);
        const int64_t now_ms = detail::steady_now_ms();
        if (last_send_ms == 0 || rev != last_sent_rev) {
            send_packet(current, 0u);
            last_sent_rev = rev;
            last_send_ms = now_ms;
        } else if (now_ms - last_send_ms >= sender_keepalive_ms_) {
            send_packet(current, kControllerFlagKeepalive);
            last_send_ms = now_ms;
        }

        if (sender_stopping_.load(std::memory_order_acquire)) break;
        const int64_t elapsed = detail::steady_now_ms() - last_send_ms;
        const int wait_ms = static_cast<int>(
            std::clamp<int64_t>(sender_keepalive_ms_ - elapsed, 1, sender_keepalive_ms_));
        pollfd pfd{sender_wake_fd_, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, wait_ms);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            uint8_t drain_buf[64];
            while (::recvfrom(sender_wake_fd_, drain_buf, sizeof(drain_buf), 0, nullptr, nullptr) >
                   0) {
            }
        }
    }

    if (sender_fast_unbind_.load(std::memory_order_acquire) && sender_udp_fd_ >= 0) {
        for (int i = 0; i < kControllerFastUnbindPackets; ++i) {
            send_packet(GamepadState{}, kControllerFlagUnbind);
        }
    }
    openssl_cleanse(pkt_buf.data(), pkt_buf.size());
    openssl_cleanse(sender_key_.data(), sender_key_.size());
    sender_key_.fill(0);
}

void PosixCompanionService::Impl::stop_controller_sender_locked(bool send_fast_unbind) {
    sender_fast_unbind_.store(send_fast_unbind, std::memory_order_release);
    sender_stopping_.store(true, std::memory_order_release);
    sender_wake_users_.fetch_or(0x80000000u, std::memory_order_acq_rel);
    while ((sender_wake_users_.load(std::memory_order_acquire) & 0x7FFFFFFFu) != 0u) {
        std::this_thread::yield();
    }
    if (sender_wake_fd_ >= 0) {
        const uint8_t b = 1;
        (void)::sendto(sender_wake_fd_, &b, 1, detail::send_flags(),
                       reinterpret_cast<const sockaddr *>(&sender_wake_addr_),
                       sizeof(sender_wake_addr_));
    }
    if (sender_thread_.joinable()) {
        sender_thread_.join();
    }
    openssl_cleanse(sender_key_.data(), sender_key_.size());
    sender_key_.fill(0);
    if (sender_udp_fd_ >= 0) {
        ::close(sender_udp_fd_);
        sender_udp_fd_ = -1;
    }
    if (sender_wake_fd_ >= 0) {
        ::close(sender_wake_fd_);
        sender_wake_fd_ = -1;
    }
    sender_tv_id_.clear();
    sender_bind_id_ = 0;
    sender_active_.store(false, std::memory_order_release);
}

void PosixCompanionService::Impl::stop_controller_sender_if_target(const std::string &tv_id,
                                                                   bool send_fast_unbind) {
    std::lock_guard<std::mutex> lock(sender_lifecycle_mutex_);
    if ((sender_active_.load(std::memory_order_acquire) || sender_thread_.joinable()) &&
        sender_tv_id_ == tv_id) {
        stop_controller_sender_locked(send_fast_unbind);
    }
}

bool PosixCompanionService::Impl::start_controller_sender(const std::string &tv_id,
                                                          const ControllerBindReply &bind) {
    std::lock_guard<std::mutex> lock(sender_lifecycle_mutex_);
    if (sender_active_.load(std::memory_order_acquire) || sender_thread_.joinable()) {
        stop_controller_sender_locked(false);
    }
    if (bind.code != StatusCode::Ok || bind.bind_id == 0u || !is_valid_nonce(bind.bind_nonce) ||
        bind.udp_port == 0u) {
        return false;
    }

    std::string host;
    std::string secret_hex;
    std::string my_id;
    {
        std::lock_guard<std::mutex> slock(state_mutex_);
        ensure_local_id_locked();
        my_id = local_id_;
        auto it = std::find_if(tvs_.begin(), tvs_.end(),
                               [&](const PairedTv &t) { return t.tv_id == tv_id; });
        if (it == tvs_.end()) return false;
        host = it->last_host;
        secret_hex = it->shared_secret_hex;
    }
    if (!is_valid_ipv4(host)) {
        cleanse_string(crypto_, secret_hex);
        return false;
    }
    std::array<uint8_t, kKeyBytes> derived_key{};
    const bool key_ok = derive_controller_input_key(crypto_, secret_hex, tv_id, my_id,
                                                    bind.bind_id, bind.bind_nonce, derived_key);
    cleanse_string(crypto_, secret_hex);
    if (!key_ok) {
        openssl_cleanse(derived_key.data(), derived_key.size());
        return false;
    }

    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(bind.udp_port);
    if (::inet_pton(AF_INET, host.c_str(), &target.sin_addr) != 1) {
        openssl_cleanse(derived_key.data(), derived_key.size());
        return false;
    }

    detail::ScopedFd udp_sock(detail::create_nonblocking_socket(SOCK_DGRAM, IPPROTO_UDP));
    if (!udp_sock.valid()) {
        openssl_cleanse(derived_key.data(), derived_key.size());
        return false;
    }
    int wake_raw = -1;
    uint16_t wake_port = 0;
    if (!detail::bind_udp_socket("127.0.0.1", 0, false, wake_raw, wake_port, nullptr)) {
        openssl_cleanse(derived_key.data(), derived_key.size());
        return false;
    }
    detail::ScopedFd wake_sock(wake_raw);

    sender_target_addr_ = target;
    sender_wake_addr_ = {};
    sender_wake_addr_.sin_family = AF_INET;
    sender_wake_addr_.sin_port = htons(wake_port);
    ::inet_pton(AF_INET, "127.0.0.1", &sender_wake_addr_.sin_addr);
    sender_tv_id_ = tv_id;
    sender_bind_id_ = bind.bind_id;
    sender_keepalive_ms_ =
        std::clamp(bind.keepalive_ms > 0 ? bind.keepalive_ms
                                         : static_cast<int>(kControllerKeepaliveMs),
                   25, 1000);
    sender_key_ = derived_key;
    openssl_cleanse(derived_key.data(), derived_key.size());
    sender_udp_fd_ = udp_sock.release();
    sender_wake_fd_ = wake_sock.release();

    tx_pad_.reset();
    sender_fast_unbind_.store(true, std::memory_order_release);
    sender_stopping_.store(false, std::memory_order_release);
    sender_active_.store(true, std::memory_order_release);
    sender_wake_users_.store(0u, std::memory_order_release);

    try {
        sender_thread_ = std::thread([this] { sender_loop(); });
    } catch (...) {
        stop_controller_sender_locked(false);
        return false;
    }
    return true;
}

void PosixCompanionService::Impl::update_controller_input(const GamepadState &state) {
    tx_pad_.store(state, true);
    uint32_t cur = sender_wake_users_.load(std::memory_order_acquire);
    while ((cur & 0x80000000u) == 0u) {
        if (sender_wake_users_.compare_exchange_weak(cur, cur + 1u, std::memory_order_acq_rel,
                                                     std::memory_order_acquire)) {
            if (sender_active_.load(std::memory_order_acquire) && sender_wake_fd_ >= 0) {
                const uint8_t b = 1;
                (void)::sendto(sender_wake_fd_, &b, 1, detail::send_flags(),
                               reinterpret_cast<const sockaddr *>(&sender_wake_addr_),
                               sizeof(sender_wake_addr_));
            }
            sender_wake_users_.fetch_sub(1u, std::memory_order_release);
            break;
        }
    }
}

void PosixCompanionService::Impl::stop_controller_sender(bool send_fast_unbind) {
    std::lock_guard<std::mutex> lock(sender_lifecycle_mutex_);
    stop_controller_sender_locked(send_fast_unbind);
}
#else
void PosixCompanionService::Impl::stop_controller_sender_if_target(const std::string &, bool) {}
void PosixCompanionService::Impl::stop_controller_sender(bool) {}
#endif

}  // namespace xs::companion
