// Wireless Phone Controller App shell wiring: TV receiver pairing/approval modals,
// portable Phone Controller Picker/PIN/approval RPCs, and Screen::CompanionController lifecycle.
#include "tv_app.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef XC_ENABLE_COMPANION_SENDER
#define XC_ENABLE_COMPANION_SENDER 1
#endif

namespace xs::tv::app_detail {
namespace {

int clamp_tv_pair_focus(int focus, bool show_unpair) {
    if (focus == 1 && !show_unpair) return 2;
    if (focus < 0) return 0;
    if (focus > 2) return 2;
    return focus;
}

#if XC_ENABLE_COMPANION_SENDER
std::string localize_companion_error(companion::StatusCode code, int retry_after_s = 0,
                                     bool approval_flow = false) {
    using companion::StatusCode;
    switch (code) {
        case StatusCode::NotSignedIn: return i18n::tr("Sign in on your TV first");
        case StatusCode::Busy: return i18n::tr("TV is busy");
        case StatusCode::TvBusy:
            return i18n::tr("TV is busy; finish current game or pair in TV Settings");
        case StatusCode::PairBusy:
            return i18n::tr("Another pairing request is already open on this TV");
        case StatusCode::Disabled: return i18n::tr("Phone controllers are disabled on this TV");
        case StatusCode::Cooldown:
            return i18n::tr_count("Please wait {n} s before trying again",
                                  std::max(1, retry_after_s > 0 ? retry_after_s : 30));
        case StatusCode::Declined: return i18n::tr("Request declined on TV");
        case StatusCode::Expired: return i18n::tr("Request expired on TV");
        case StatusCode::AuthFailed:
            return approval_flow ? i18n::tr("Pairing verification failed")
                                 : i18n::tr("Incorrect PIN");
        case StatusCode::LockedOut:
            return i18n::tr_count("Too many attempts. Try again in {n} s",
                                  std::max(1, retry_after_s > 0 ? retry_after_s : 30));
        case StatusCode::PairingClosed: return i18n::tr("Pairing is closed on this TV");
        case StatusCode::FingerprintMismatch: return i18n::tr("TV security verification failed");
        case StatusCode::NetworkError:
        case StatusCode::Timeout: return i18n::tr("TV unreachable");
        default: return i18n::tr("Couldn't connect controller");
    }
}

std::string localize_error_code(const std::string &code, int retry_after_s = 0,
                                bool approval_flow = false) {
    return localize_companion_error(companion::parse_status_code(code), retry_after_s,
                                    approval_flow);
}

std::string localize_controller_bind_error(const std::string &code) {
    return i18n::tr(companion::controller_bind_error_message_key(code));
}

int parse_retry_after_from_key(const std::string &message_key) {
    const size_t colon = message_key.rfind(':');
    if (colon == std::string::npos || colon + 1 >= message_key.size()) return 0;
    int val = 0;
    for (size_t i = colon + 1; i < message_key.size(); ++i) {
        const char c = message_key[i];
        if (c < '0' || c > '9') return 0;
        val = val * 10 + (c - '0');
        if (val > 3600) return 3600;
    }
    return val;
}

void apply_keypad_press(screens::CastModalState &m, int idx, bool &do_back, bool &do_submit) {
    do_back = false;
    do_submit = false;
    const bool manual = (m.view == screens::CastModalView::ManualIp);
    const bool editing_host = manual && m.editing_host;
    auto append_char = [&](char c) {
        if (editing_host) {
            if (m.host_input.size() < 21) m.host_input.push_back(c);
        } else {
            if (c >= '0' && c <= '9' && m.pin_input.size() < 6) {
                m.pin_input.push_back(c);
                if (m.pin_input.size() == 6) m.key_focus = 15;
            }
        }
    };
    if (idx >= 0 && idx <= 8) {
        append_char(static_cast<char>('1' + idx));
    } else if (idx == 9) {
        if (manual) {
            if (editing_host) append_char('.');
        } else {
            m.pin_input.clear();
        }
    } else if (idx == 10) {
        append_char('0');
    } else if (idx == 11) {
        if (editing_host) {
            if (!m.host_input.empty()) m.host_input.pop_back();
        } else {
            if (!m.pin_input.empty()) m.pin_input.pop_back();
        }
    } else if (idx == 12 && manual) {
        if (editing_host) append_char(':');
    } else if (idx == 13 && manual) {
        if (editing_host) m.host_input.clear();
        else m.pin_input.clear();
    } else if (idx == 14) {
        do_back = true;
    } else if (idx == 15) {
        do_submit = true;
    }
    m.error.clear();
}
#endif

}  // namespace

std::string App::companion_tv_label() const {
    const std::string pid = platform_.platform_id() ? platform_.platform_id() : "";
    if (pid == "webos") return "OpenXCloud TV (webOS)";
    if (pid == "android") return "OpenXCloud TV (Android TV)";
    if (pid == "tizen") return "OpenXCloud TV (Tizen)";
    return "OpenXCloud TV";
}

std::string App::companion_device_label() const {
    const auto caps = platform_.capabilities();
    if (caps.form_factor == ports::FormFactor::Tablet) return "Android Tablet";
    if (caps.form_factor == ports::FormFactor::Phone) return "Android Phone";
    return "OpenXCloud";
}

void App::init_companion() {
    if (!companion_) return;
    companion_->set_wake_callback([this] { request_shell_event(shell_event::kCompanion); });
    if (companion_receiver_active_setting()) {
        sync_companion_receiver_state();
    }
}

void App::shutdown_companion(bool &detached) {
    exit_companion_controller(/*send_tcp_unbind=*/false, /*return_to_home=*/false);
    companion_rpc_shutdown_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
        companion_rpc_cancel_.store(true, std::memory_order_release);
        companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        pending_companion_rpc_ = nullptr;
        companion_rpc_result_.reset();
        companion_approval_pending_.reset();
    }
    if (join_or_detach_thread(companion_rpc_thread_, nonblocking_wait_,
                              companion_rpc_done_.load(std::memory_order_acquire))) {
        detached = true;
    }
    platform_.set_companion_multicast_lock(false);
    if (companion_) {
        companion_->stop_controller_sender(true);
        companion_->set_wake_callback({});
        companion_->cancel_pending_approval();
        companion_->stop();
    }
}

companion::ApprovalEligibility App::approval_eligibility_locked() const {
    companion::TvApprovalUiContext ui_ctx;
    ui_ctx.receiver_enabled = companion_receiver_active_setting();
    ui_ctx.signed_in = sign_in_.has_session();
    ui_ctx.on_sign_in_screen = (screen_ == Screen::SignIn);
    ui_ctx.add_account_active = add_account_active_.load(std::memory_order_acquire);
    ui_ctx.streaming_screen = (screen_ == Screen::Streaming);
    ui_ctx.active_pip = (session_overlay_ && stream_ != nullptr);
    ui_ctx.active_session = session_use_case_.active();
    ui_ctx.boot_intro_or_busy = (screen_ == Screen::BootIntro || screen_ == Screen::Busy);
    ui_ctx.error_screen = (screen_ == Screen::Error);
    ui_ctx.tv_pair_modal_open = tv_pair_modal_.open;
    ui_ctx.blocking_dialog_open = preflight_state_.open ||
                                  (shell_.confirm != screens::kConfirmNone) ||
                                  (settings_confirm_action_ != 0) ||
                                  (update_dialog_ != screens::update_dialog::kNone) ||
                                  rollback_dialog_ || diagnostics_dialog_ ||
                                  pair_state_.confirm_unpair;
    return companion::evaluate_tv_approval_eligibility(ui_ctx);
}

void App::sync_companion_receiver_state() {
    if (!companion_receiver_enabled()) return;
    const bool want_running = companion_receiver_active_setting() && sign_in_.has_session();
    if (want_running && !companion_->running()) {
        ports::CompanionConfig cfg;
        cfg.udp_port = companion::kDefaultPort;
        cfg.tcp_port = companion::kDefaultPort;
        cfg.tv_label = companion_tv_label();
        cfg.device_label = companion_device_label();
        cfg.capabilities = companion::caps::kController;

        ports::CompanionReceiverHandler handler;
        handler.get_status = [this] { return companion_build_status(); };
        handler.on_peer_unpaired = [this](const std::string &) {
            const companion::PairingSessionInfo info = companion_->pairing_info();
            const int paired_count = static_cast<int>(companion_->paired_peers().size());
            const bool rx_active = companion_->running();
            std::lock_guard<std::mutex> lock(m_);
            if (tv_pair_modal_.open) {
                apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
            }
            refresh_settings_rows();
            toasts_.push("companion_unpair", i18n::tr("Device unpaired"), clock_.monotonic_ms(), 3000);
            mark_ui_dirty();
        };
        handler.on_state_changed = [this]() {
            const companion::PairingSessionInfo info = companion_->pairing_info();
            const int paired_count = static_cast<int>(companion_->paired_peers().size());
            const bool rx_active = companion_->running();
            std::lock_guard<std::mutex> lock(m_);
            if (tv_pair_modal_.open) {
                apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
            }
            refresh_settings_rows();
            mark_ui_dirty();
        };
        handler.check_approval_eligible = [this]() {
            std::lock_guard<std::mutex> lock(m_);
            return approval_eligibility_locked();
        };
        handler.on_incoming_pair_request = [this](const companion::ApprovalPromptInfo &prompt) {
            if (!prompt.active) return;
            // Query live pending state strictly outside m_ to avoid locking order inversion.
            const companion::ApprovalPromptInfo live =
                companion_ ? companion_->pending_approval_info() : companion::ApprovalPromptInfo{};
            bool should_cancel_pending = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                const companion::ApprovalEligibility elig = approval_eligibility_locked();
                const bool stale = !live.active || live.request_id != prompt.request_id;
                if (stale || !companion::is_approval_eligible(elig)) {
                    should_cancel_pending = live.active && live.request_id == prompt.request_id;
                } else {
                    tv_approval_modal_ = {};
                    tv_approval_modal_.open = true;
                    tv_approval_modal_.request_id = prompt.request_id;
                    tv_approval_modal_.device_name = prompt.device_name;
                    tv_approval_modal_.match_code = prompt.match_code;
                    tv_approval_modal_.expires_in_s =
                        prompt.expires_in_ms > 0
                            ? static_cast<int>((prompt.expires_in_ms + 999) / 1000)
                            : 30;
                    tv_approval_modal_.focus = 0;  // 1-click OK on Allow (armed after 400 ms).
                    tv_approval_opened_ms_ = clock_.monotonic_ms();
                    tv_approval_last_shown_s_ = tv_approval_modal_.expires_in_s;
                    mark_ui_dirty();
                    wake_ui();
                    return;
                }
            }
            if (should_cancel_pending && companion_) {
                companion_->cancel_pending_approval();
            }
        };
        handler.on_pair_request_closed = [this](const std::string &request_id) {
            std::lock_guard<std::mutex> lock(m_);
            if (tv_approval_modal_.open &&
                (request_id.empty() || tv_approval_modal_.request_id == request_id)) {
                (void)close_tv_approval_modal_locked();
            }
        };
        handler.check_controller_bind_eligible = [this]() {
            companion::ControllerBindEligibility elig;
            {
                std::lock_guard<std::mutex> lock(m_);
                elig.receiver_enabled = companion_receiver_active_setting();
                elig.signed_in = sign_in_.has_session() && screen_ != Screen::SignIn;
            }
            elig.has_free_slot = gamepads_.has_free_companion_slot();
            return elig;
        };
        handler.on_controller_presence_changed = [this](bool connected, const std::string &) {
            std::lock_guard<std::mutex> lock(m_);
            toasts_.push("companion_controller",
                         connected ? i18n::tr("Phone controller connected")
                                   : i18n::tr("Phone controller disconnected"),
                         clock_.monotonic_ms(), 3000);
            mark_ui_dirty();
            mark_stream_dirty();
        };

        std::string err;
        if (companion_->start_receiver(cfg, std::move(handler), &err)) {
            if (app_backgrounded_) {
                companion_->set_paused(true);
                platform_.set_companion_multicast_lock(false);
            } else {
                platform_.set_companion_multicast_lock(true);
            }
            LOGI("companion", "Phone controller receiver listening (udp=%u, tcp=%u)",
                 static_cast<unsigned>(companion_->bound_udp_port()),
                 static_cast<unsigned>(companion_->bound_tcp_port()));
        } else {
            LOGW("companion", "Failed to start phone controller receiver: %s", err.c_str());
            std::lock_guard<std::mutex> lock(m_);
            toasts_.push("companion_err", i18n::tr("Couldn't start phone controller receiver"),
                         clock_.monotonic_ms(), 4000);
            mark_ui_dirty();
        }
    } else if (!want_running) {
        {
            std::lock_guard<std::mutex> lock(m_);
            (void)close_tv_approval_modal_locked();
        }
        companion_->cancel_pending_approval();
        platform_.set_companion_multicast_lock(false);
        if (companion_->running()) {
            companion_->stop();
            LOGI("companion", "Phone controller receiver stopped");
        }
    }
}

void App::set_companion_background(bool background) {
    if (!companion_) return;
    if (background) {
        exit_companion_controller(/*send_tcp_unbind=*/false, /*return_to_home=*/true);
        bool was_pair_open = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            was_pair_open = close_tv_companion_pair_modal_locked();
            (void)close_tv_approval_modal_locked();
#if XC_ENABLE_COMPANION_SENDER
            if (cast_modal_.open &&
                cast_modal_.view == screens::CastModalView::WaitingApproval) {
                cast_modal_.view = screens::CastModalView::Picker;
                cast_modal_.busy = false;
                cast_modal_.approval_code.clear();
                cast_modal_.error.clear();
                sync_cast_modal_anim_atomic_locked();
                mark_ui_dirty();
                mark_stream_dirty();
            } else if (cast_modal_.open && (cast_modal_.scanning || cast_modal_.busy)) {
                cast_modal_.scanning = false;
                cast_modal_.busy = false;
                cast_modal_.busy_message.clear();
                sync_cast_modal_anim_atomic_locked();
                mark_ui_dirty();
                mark_stream_dirty();
            }
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            const bool running = companion_rpc_running_.load(std::memory_order_acquire);
            const auto active_op = static_cast<CompanionRpcKind>(
                companion_rpc_active_kind_.load(std::memory_order_acquire));
            const bool has_res = companion_rpc_result_.has_value();
            const CompanionRpcKind queued_op =
                has_res ? companion_rpc_result_->kind : CompanionRpcKind::Discover;
            const auto plan =
                companion::plan_background_cast_cancel(running, active_op, has_res, queued_op);
            if (plan.bump_generation) companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
            if (plan.set_cancel_flag) companion_rpc_cancel_.store(true, std::memory_order_release);
            if (plan.clear_pending_continuation) pending_companion_rpc_ = nullptr;
            if (plan.clear_approval_pending) companion_approval_pending_.reset();
            if (plan.clear_queued_result) companion_rpc_result_.reset();
#endif
        }
        if (was_pair_open) companion_->close_pairing();
        companion_->cancel_pending_approval();
        companion_->set_paused(true);
        platform_.set_companion_multicast_lock(false);
        return;
    }
    if (companion_receiver_active_setting() && sign_in_.has_session()) {
        if (!companion_->running()) {
            sync_companion_receiver_state();
        } else {
            companion_->set_paused(false);
            platform_.set_companion_multicast_lock(true);
        }
    }
}

void App::wipe_companion_state(bool reset_receiver_setting) {
    exit_companion_controller(/*send_tcp_unbind=*/false, /*return_to_home=*/true);
    companion_resync_pending_.store(false, std::memory_order_release);
    companion_wipe_pending_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
        companion_rpc_cancel_.store(true, std::memory_order_release);
        companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        pending_companion_rpc_ = nullptr;
        companion_rpc_result_.reset();
        companion_approval_pending_.reset();
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        (void)close_tv_companion_pair_modal_locked();
        (void)close_tv_approval_modal_locked();
        if (cast_modal_.open) close_cast_modal_locked();
        last_discovered_tvs_.clear();
        if (reset_receiver_setting) settings_.companion_receiver = 0;
    }
    platform_.set_companion_multicast_lock(false);
    if (!companion_) return;
    companion_->close_pairing();
    companion_->cancel_pending_approval();
    companion_->wipe_all();
    if (companion_->running()) {
        companion_->stop();
        LOGI("companion", "Phone controller receiver stopped on wipe");
    }
}

void App::service_companion_events() {
    const bool do_wipe = companion_wipe_pending_.exchange(false, std::memory_order_acq_rel);
    const bool do_resync = companion_resync_pending_.exchange(false, std::memory_order_acq_rel);
    if (do_wipe) wipe_companion_state(false);
    if (do_resync) sync_companion_receiver_state();
    if (companion_) companion_->poll_main();
    poll_companion_rpc();
}

// ---- TV Receiver Status --------------------------------------------------------------------

companion::TvStatusSnapshot App::companion_build_status() {
    companion::TvStatusSnapshot snap;
    snap.label = companion_tv_label();
    snap.caps = companion::caps::kController;
    std::lock_guard<std::mutex> lock(m_);
    snap.signed_in = sign_in_.has_session() && screen_ != Screen::SignIn;
    snap.busy = screen_ == Screen::BootIntro || screen_ == Screen::Busy ||
                add_account_active_.load(std::memory_order_acquire);
    const auto active = session_use_case_.active() ? session_use_case_.target() : std::nullopt;
    snap.active_session = active.has_value() && stream_ != nullptr;
    return snap;
}

// ---- TV Pairing Modal Lifecycle ------------------------------------------------------------

void App::apply_tv_pair_modal_info_locked(const companion::PairingSessionInfo &info, int paired_count,
                                          bool receiver_active) {
    tv_pair_modal_.receiver_active = receiver_active;
    tv_pair_modal_.locked_out = info.locked_out;
    tv_pair_modal_.tv_label = info.label.empty() ? companion_tv_label() : info.label;
    tv_pair_modal_.host = info.host;
    tv_pair_modal_.tcp_port =
        info.tcp_port != 0 ? info.tcp_port : (companion_ ? companion_->bound_tcp_port() : 0);
    tv_pair_modal_.pin = info.pin;
    tv_pair_modal_.qr_uri = info.qr_uri;
    tv_pair_modal_.expires_in_s =
        info.expires_in_ms > 0 ? static_cast<int>((info.expires_in_ms + 999) / 1000) : 0;
    tv_pair_modal_.lockout_remaining_s =
        info.lockout_remaining_ms > 0 ? static_cast<int>((info.lockout_remaining_ms + 999) / 1000) : 0;
    tv_pair_modal_.paired_count = paired_count;
    tv_pair_modal_.focus = clamp_tv_pair_focus(tv_pair_modal_.focus, paired_count > 0);
    tv_pair_last_shown_s_ =
        tv_pair_modal_.locked_out ? tv_pair_modal_.lockout_remaining_s : tv_pair_modal_.expires_in_s;
    mark_ui_dirty();
}

void App::tick_tv_pair_modal_countdown() {
    if (!companion_) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!tv_pair_modal_.open) return;
    }
    // Query companion state strictly outside m_.
    const companion::PairingSessionInfo info = companion_->pairing_info();
    const int paired_count = static_cast<int>(companion_->paired_peers().size());
    const bool rx_active = companion_->running();
    const int shown_s = info.locked_out
                            ? (info.lockout_remaining_ms > 0
                                   ? static_cast<int>((info.lockout_remaining_ms + 999) / 1000)
                                   : 0)
                            : (info.expires_in_ms > 0
                                   ? static_cast<int>((info.expires_in_ms + 999) / 1000)
                                   : 0);
    std::lock_guard<std::mutex> lock(m_);
    if (!tv_pair_modal_.open) return;
    if (shown_s != tv_pair_last_shown_s_ || paired_count != tv_pair_modal_.paired_count ||
        info.locked_out != tv_pair_modal_.locked_out || info.pin != tv_pair_modal_.pin ||
        rx_active != tv_pair_modal_.receiver_active) {
        apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
    }
}

void App::open_tv_companion_pair_modal() {
    if (!companion_receiver_enabled()) return;
    bool need_save = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        (void)close_tv_approval_modal_locked();
        if (!companion_receiver_active_setting()) {
            settings_.companion_receiver = 1;
            need_save = true;
        }
    }
    if (need_save) settings_.save(storage_);
    companion_->cancel_pending_approval();
    sync_companion_receiver_state();
    // Open pairing (getifaddrs / ioctl) strictly outside m_.
    const companion::PairingSessionInfo info = companion_->open_pairing(false);
    const int paired_count = static_cast<int>(companion_->paired_peers().size());
    const bool rx_active = companion_->running();
    {
        std::lock_guard<std::mutex> lock(m_);
        tv_pair_modal_ = {};
        tv_pair_modal_.open = true;
        tv_pair_modal_.focus = 2;  // Safe default focus: Close.
        tv_pair_modal_.status_error =
            rx_active ? std::string() : std::string(i18n::tr("Couldn't start phone controller receiver"));
        apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
        refresh_settings_rows();
    }
    mark_ui_dirty();
    wake_ui();
}

bool App::close_tv_companion_pair_modal_locked() {
    if (!tv_pair_modal_.open) return false;
    tv_pair_modal_.open = false;
    tv_pair_modal_.confirm_unpair_all = false;
    tv_pair_modal_.confirm_focus = 1;
    tv_pair_last_shown_s_ = -1;
    refresh_settings_rows();
    mark_ui_dirty();
    return true;
}

bool App::tv_pair_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (!tv_pair_modal_.open) return false;
    if (tv_pair_modal_.confirm_unpair_all) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            tv_pair_modal_.confirm_unpair_all = false;
            tv_pair_modal_.confirm_focus = 1;
        } else if (k == UiAction::Confirm) {
            const bool do_unpair = tv_pair_modal_.confirm_focus == 0;
            tv_pair_modal_.confirm_unpair_all = false;
            tv_pair_modal_.confirm_focus = 1;
            if (do_unpair && companion_) {
                lock.unlock();
                companion_->wipe_all();
                const companion::PairingSessionInfo info = companion_->open_pairing(true);
                const int paired_count = static_cast<int>(companion_->paired_peers().size());
                const bool rx_active = companion_->running();
                lock.lock();
                if (tv_pair_modal_.open) {
                    apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
                }
                refresh_settings_rows();
                toasts_.push("companion_unpair", i18n::tr("Device unpaired"),
                             clock_.monotonic_ms(), 3500);
            }
        } else {
            tv_pair_modal_.confirm_focus =
                application::step_two_button_dialog_focus(tv_pair_modal_.confirm_focus, k, true);
        }
        mark_ui_dirty();
        return true;
    }

    const bool show_unpair = tv_pair_modal_.paired_count > 0;
    if (k == UiAction::Back || k == UiAction::Exit) {
        const bool was_open = close_tv_companion_pair_modal_locked();
        if (was_open && companion_) {
            lock.unlock();
            companion_->close_pairing();
            lock.lock();
        }
    } else if (k == UiAction::Up) {
        if (tv_pair_modal_.focus == 2) tv_pair_modal_.focus = show_unpair ? 1 : 0;
        else if (tv_pair_modal_.focus == 1) tv_pair_modal_.focus = 0;
    } else if (k == UiAction::Down) {
        if (tv_pair_modal_.focus == 0) tv_pair_modal_.focus = show_unpair ? 1 : 2;
        else if (tv_pair_modal_.focus == 1) tv_pair_modal_.focus = 2;
    } else if (k == UiAction::Confirm) {
        if (tv_pair_modal_.focus == 0 && companion_) {
            lock.unlock();
            const companion::PairingSessionInfo info = companion_->open_pairing(true);
            const int paired_count = static_cast<int>(companion_->paired_peers().size());
            const bool rx_active = companion_->running();
            lock.lock();
            if (tv_pair_modal_.open) {
                apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
            }
        } else if (tv_pair_modal_.focus == 1 && show_unpair) {
            tv_pair_modal_.confirm_unpair_all = true;
            tv_pair_modal_.confirm_focus = 1;
        } else {
            const bool was_open = close_tv_companion_pair_modal_locked();
            if (was_open && companion_) {
                lock.unlock();
                companion_->close_pairing();
                lock.lock();
            }
        }
    }
    mark_ui_dirty();
    return true;
}

bool App::tv_pair_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock) {
    if (!tv_pair_modal_.open) return false;
    using namespace screens::hit;
    if (tv_pair_modal_.confirm_unpair_all) {
        if (hit_id == kDialogConfirm) {
            tv_pair_modal_.confirm_focus = 0;
            tv_pair_modal_key_locked(UiAction::Confirm, lock);
        } else if (hit_id == kDialogCancel) {
            tv_pair_modal_key_locked(UiAction::Back, lock);
        }
        return true;
    }
    if (hit_id == kCastModalClose || hit_id == kCastModalDismiss) {
        const bool was_open = close_tv_companion_pair_modal_locked();
        if (was_open && companion_) {
            lock.unlock();
            companion_->close_pairing();
            lock.lock();
        }
    } else if (hit_id == kCastModalNewPin && companion_) {
        tv_pair_modal_.focus = 0;
        lock.unlock();
        const companion::PairingSessionInfo info = companion_->open_pairing(true);
        const int paired_count = static_cast<int>(companion_->paired_peers().size());
        const bool rx_active = companion_->running();
        lock.lock();
        if (tv_pair_modal_.open) {
            apply_tv_pair_modal_info_locked(info, paired_count, rx_active);
        }
    } else if (hit_id == kCastModalUnpairAll && tv_pair_modal_.paired_count > 0) {
        tv_pair_modal_.focus = 1;
        tv_pair_modal_.confirm_unpair_all = true;
        tv_pair_modal_.confirm_focus = 1;
    }
    mark_ui_dirty();
    return true;
}

// ---- TV 1-Click Approval Modal Lifecycle ---------------------------------------------------

bool App::close_tv_approval_modal_locked() {
    if (!tv_approval_modal_.open) return false;
    tv_approval_modal_ = {};
    tv_approval_last_shown_s_ = -1;
    tv_approval_opened_ms_ = 0;
    mark_ui_dirty();
    return true;
}

void App::cancel_tv_approval_prompt() {
    {
        std::lock_guard<std::mutex> lock(m_);
        (void)close_tv_approval_modal_locked();
    }
    if (companion_) companion_->cancel_pending_approval();
}

void App::tick_tv_approval_modal_countdown() {
    if (!companion_) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!tv_approval_modal_.open) return;
    }
    // Query companion state strictly outside m_.
    const companion::ApprovalPromptInfo info = companion_->pending_approval_info();
    std::lock_guard<std::mutex> lock(m_);
    if (!tv_approval_modal_.open) return;
    if (!info.active || info.request_id != tv_approval_modal_.request_id) {
        (void)close_tv_approval_modal_locked();
        return;
    }
    const int rem_s =
        info.expires_in_ms > 0 ? static_cast<int>((info.expires_in_ms + 999) / 1000) : 0;
    if (rem_s != tv_approval_last_shown_s_) {
        tv_approval_modal_.expires_in_s = rem_s;
        tv_approval_last_shown_s_ = rem_s;
        mark_ui_dirty();
    }
}

bool App::tv_approval_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (!tv_approval_modal_.open) return false;
    const int64_t elapsed_ms =
        std::max<int64_t>(0, clock_.monotonic_ms() - tv_approval_opened_ms_);
    const auto outcome =
        application::step_tv_approval_modal(tv_approval_modal_.focus, k, elapsed_ms);
    if (outcome == application::TvApprovalModalOutcome::Allow) {
        const std::string req_id = tv_approval_modal_.request_id;
        const std::string dev_name = tv_approval_modal_.device_name;
        (void)close_tv_approval_modal_locked();
        bool approved = false;
        if (companion_) {
            lock.unlock();
            approved = companion_->approve_pair_request(req_id);
            lock.lock();
        }
        if (approved) {
            refresh_settings_rows();
            const std::string label = dev_name.empty() ? std::string("Phone") : dev_name;
            toasts_.push("companion_pair", i18n::tr_replace("Paired with {tv}", "{tv}", label),
                         clock_.monotonic_ms(), 4000);
        }
    } else if (outcome == application::TvApprovalModalOutcome::Decline) {
        const std::string req_id = tv_approval_modal_.request_id;
        (void)close_tv_approval_modal_locked();
        if (companion_) {
            lock.unlock();
            (void)companion_->decline_pair_request(req_id);
            lock.lock();
        }
    }
    mark_ui_dirty();
    return true;
}

bool App::tv_approval_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock) {
    if (!tv_approval_modal_.open) return false;
    using namespace screens::hit;
    if (hit_id == kCastApprovalAllow) {
        tv_approval_modal_.focus = 0;
        return tv_approval_modal_key_locked(UiAction::Confirm, lock);
    }
    if (hit_id == kCastApprovalDecline || hit_id == kCastModalDismiss) {
        return tv_approval_modal_key_locked(UiAction::Back, lock);
    }
    return true;
}

// ---- Phone / Tablet Sender Picker & Wireless Phone Controller RPCs -------------------------

#if XC_ENABLE_COMPANION_SENDER

void App::sync_cast_modal_anim_atomic_locked() {
    cast_modal_animating_atomic_.store(
        cast_modal_.open && (cast_modal_.scanning || cast_modal_.busy),
        std::memory_order_release);
}

void App::sync_cast_modal_peers_locked() {
    if (!companion_) return;
    const auto saved = companion_->paired_tvs();

    std::unordered_map<std::string, companion::DiscoveredTv> seen_by_id;
    for (const auto &d : last_discovered_tvs_) seen_by_id[d.tv_id] = d;

    cast_modal_.paired.clear();
    for (const auto &tv : saved) {
        if (cast_modal_.paired.size() >= 8) break;
        screens::CastPeerRow row;
        row.tv_id = tv.tv_id;
        row.label = tv.label;
        row.host = tv.last_host;
        row.tcp_port = tv.tcp_port;
        row.caps = tv.caps;
        auto it = seen_by_id.find(tv.tv_id);
        if (it != seen_by_id.end()) {
            row.online = true;
            row.host = it->second.host;
            row.tcp_port = it->second.tcp_port;
            row.pairing_open = it->second.pairing_open;
            if (it->second.caps != 0u) row.caps = it->second.caps;
        }
        cast_modal_.paired.push_back(std::move(row));
    }

    cast_modal_.discovered.clear();
    for (const auto &d : last_discovered_tvs_) {
        if (cast_modal_.discovered.size() >= 8) break;
        const bool already_paired = std::any_of(
            saved.begin(), saved.end(),
            [&](const companion::PairedTv &tv) { return tv.tv_id == d.tv_id; });
        if (already_paired) continue;
        screens::CastPeerRow row;
        row.tv_id = d.tv_id;
        row.label = d.label;
        row.host = d.host;
        row.tcp_port = d.tcp_port;
        row.online = true;
        row.pairing_open = d.pairing_open;
        row.caps = d.caps;
        cast_modal_.discovered.push_back(std::move(row));
    }

    const int max_focus = static_cast<int>(cast_modal_.paired.size() + cast_modal_.discovered.size()) + 2;
    cast_modal_.focus = std::clamp(cast_modal_.focus, 0, max_focus);
    cast_modal_.peer_subfocus = std::clamp(cast_modal_.peer_subfocus, 0, 1);
}

void App::open_cast_modal(bool auto_scan) {
    if (!companion_sender_enabled()) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        cast_modal_ = {};
        cast_modal_.open = true;
        cast_modal_.view = screens::CastModalView::Picker;
        cast_modal_open_atomic_.store(true, std::memory_order_release);
        sync_cast_modal_peers_locked();
        sync_cast_modal_anim_atomic_locked();
        refresh_input_live_locked();
        mark_ui_dirty();
        mark_stream_dirty();
    }
    if (auto_scan) start_cast_discover();
    wake_ui();
}

void App::close_cast_modal_locked() {
    if (!cast_modal_.open) return;
    cast_modal_.open = false;
    cast_modal_.busy = false;
    cast_modal_.scanning = false;
    cast_modal_.error.clear();
    cast_modal_.busy_message.clear();
    cast_modal_open_atomic_.store(false, std::memory_order_release);
    cast_modal_animating_atomic_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
        const bool running = companion_rpc_running_.load(std::memory_order_acquire);
        const auto active_op = static_cast<CompanionRpcKind>(
            companion_rpc_active_kind_.load(std::memory_order_acquire));
        const auto plan = companion::plan_close_phone_controller_modal(
            running, active_op, companion_rpc_result_.has_value());
        if (plan.bump_generation) companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        if (plan.set_cancel_flag) companion_rpc_cancel_.store(true, std::memory_order_release);
        if (plan.clear_pending_continuation) pending_companion_rpc_ = nullptr;
        if (plan.clear_approval_pending) companion_approval_pending_.reset();
        if (plan.clear_queued_result) companion_rpc_result_.reset();
    }
    refresh_input_live_locked();
    mark_ui_dirty();
    mark_stream_dirty();
}

App::CompanionRpcDispatch App::schedule_or_preempt_companion_rpc(CompanionRpcKind kind,
                                                                 std::function<void()> launch) {
    std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
    if (companion_rpc_running_.load(std::memory_order_acquire)) {
        const auto active_kind = static_cast<CompanionRpcKind>(
            companion_rpc_active_kind_.load(std::memory_order_acquire));
        if (companion::companion_rpc_is_preemptable(active_kind, kind)) {
            companion_rpc_cancel_.store(true, std::memory_order_release);
            companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
            pending_companion_rpc_ = std::move(launch);
            return CompanionRpcDispatch::QueuedAfterScan;
        }
        return CompanionRpcDispatch::Busy;
    }
    return CompanionRpcDispatch::StartNow;
}

void App::start_cast_discover() {
    if (!companion_sender_enabled()) return;
    if (schedule_or_preempt_companion_rpc(CompanionRpcKind::Discover, {}) !=
        CompanionRpcDispatch::StartNow) {
        return;
    }
    if (companion_rpc_thread_.joinable()) companion_rpc_thread_.join();

    {
        std::lock_guard<std::mutex> lock(m_);
        cast_modal_.scanning = true;
        cast_modal_.error.clear();
        sync_cast_modal_anim_atomic_locked();
        mark_ui_dirty();
        mark_stream_dirty();
    }

    const uint32_t gen = companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    companion_rpc_cancel_.store(false, std::memory_order_release);
    companion_rpc_active_kind_.store(static_cast<uint8_t>(CompanionRpcKind::Discover),
                                     std::memory_order_release);
    companion_rpc_running_.store(true, std::memory_order_release);
    companion_rpc_done_.store(false, std::memory_order_release);
    companion_rpc_thread_ = std::thread([this, gen] {
        ThreadDoneGuard done{companion_rpc_done_};
        auto cancelled = [this] { return companion_rpc_cancel_.load(std::memory_order_acquire); };
        CompanionRpcResult out;
        out.kind = CompanionRpcKind::Discover;
        out.gen = gen;
        out.discovered = companion_->discover_tvs(1500, {}, companion::kDefaultPort, cancelled);
        {
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            companion_rpc_result_ = std::move(out);
            companion_rpc_running_.store(false, std::memory_order_release);
        }
        request_shell_event(shell_event::kCompanion);
    });
}

void App::start_cast_pair(const std::string &host, uint16_t port, const std::string &pin) {
    if (!companion_sender_enabled()) return;
    const CompanionRpcDispatch disp = schedule_or_preempt_companion_rpc(
        CompanionRpcKind::Pair, [this, host, port, pin] { start_cast_pair(host, port, pin); });
    if (disp == CompanionRpcDispatch::Busy) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        cast_modal_.scanning = false;
        cast_modal_.busy = true;
        cast_modal_.busy_message = i18n::tr("Pairing...");
        cast_modal_.error.clear();
        sync_cast_modal_anim_atomic_locked();
        mark_ui_dirty();
        mark_stream_dirty();
    }
    if (disp == CompanionRpcDispatch::QueuedAfterScan) return;
    if (companion_rpc_thread_.joinable()) companion_rpc_thread_.join();

    const std::string dev_label = companion_device_label();
    const uint32_t gen = companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    companion_rpc_cancel_.store(false, std::memory_order_release);
    companion_rpc_active_kind_.store(static_cast<uint8_t>(CompanionRpcKind::Pair),
                                     std::memory_order_release);
    companion_rpc_running_.store(true, std::memory_order_release);
    companion_rpc_done_.store(false, std::memory_order_release);
    companion_rpc_thread_ = std::thread([this, gen, host, port, pin, dev_label] {
        ThreadDoneGuard done{companion_rpc_done_};
        auto cancelled = [this] { return companion_rpc_cancel_.load(std::memory_order_acquire); };
        CompanionRpcResult out;
        out.kind = CompanionRpcKind::Pair;
        out.gen = gen;
        auto res = companion_->pair_with_tv(host, port, pin, {}, dev_label, 4000, cancelled);
        if (res) {
            out.paired_tv = *res;
        } else {
            out.transport_ok = false;
            out.error_code = res.error().code;
        }
        {
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            companion_rpc_result_ = std::move(out);
            companion_rpc_running_.store(false, std::memory_order_release);
        }
        request_shell_event(shell_event::kCompanion);
    });
}

void App::start_cast_approval_pair(const std::string &tv_id, const std::string &tv_label,
                                   const std::string &host, uint16_t port) {
    if (!companion_sender_enabled() || host.empty() || port == 0) return;
    const CompanionRpcDispatch disp = schedule_or_preempt_companion_rpc(
        CompanionRpcKind::ApprovalPair, [this, tv_id, tv_label, host, port] {
            start_cast_approval_pair(tv_id, tv_label, host, port);
        });
    if (disp == CompanionRpcDispatch::Busy) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        cast_modal_.view = screens::CastModalView::WaitingApproval;
        cast_modal_.target_tv_id = tv_id;
        cast_modal_.target_label = tv_label;
        cast_modal_.host_input = host + ":" + std::to_string(port);
        cast_modal_.pin_input.clear();
        cast_modal_.approval_code.clear();
        cast_modal_.approval_expires_in_s = static_cast<int>(companion::kApprovalPromptTtlMs / 1000);
        cast_modal_.approval_focus = 0;
        cast_modal_.scanning = false;
        cast_modal_.busy = true;
        cast_modal_.busy_message.clear();
        cast_modal_.error.clear();
        sync_cast_modal_anim_atomic_locked();
        mark_ui_dirty();
        mark_stream_dirty();
    }
    if (disp == CompanionRpcDispatch::QueuedAfterScan) return;
    if (companion_rpc_thread_.joinable()) companion_rpc_thread_.join();

    const std::string dev_label = companion_device_label();
    uint32_t gen = 0;
    {
        std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
        gen = companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
        companion_approval_pending_.reset();
        companion_approval_pending_gen_ = gen;
        companion_rpc_cancel_.store(false, std::memory_order_release);
        companion_rpc_shutdown_.store(false, std::memory_order_release);
        companion_rpc_active_kind_.store(static_cast<uint8_t>(CompanionRpcKind::ApprovalPair),
                                         std::memory_order_release);
        companion_rpc_running_.store(true, std::memory_order_release);
    }
    companion_rpc_done_.store(false, std::memory_order_release);
    companion_rpc_thread_ = std::thread([this, gen, host, port, dev_label] {
        ThreadDoneGuard done{companion_rpc_done_};
        auto cancelled = [this] { return companion_rpc_cancel_.load(std::memory_order_acquire); };
        auto fast_shutdown = [this] {
            return companion_rpc_shutdown_.load(std::memory_order_acquire);
        };
        auto on_pending = [this, gen](const companion::ApprovalPendingInfo &info) {
            {
                std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
                if (gen != companion_rpc_gen_.load(std::memory_order_acquire)) return;
                companion_approval_pending_ = info;
                companion_approval_pending_gen_ = gen;
            }
            request_shell_event(shell_event::kCompanion);
        };
        CompanionRpcResult out;
        out.kind = CompanionRpcKind::ApprovalPair;
        out.gen = gen;
        auto res = companion_->request_pair_approval(host, port, dev_label, on_pending, 35000,
                                                     cancelled, fast_shutdown);
        if (res) {
            out.paired_tv = *res;
        } else {
            out.transport_ok = false;
            out.error_code = res.error().code;
            out.retry_after_s = parse_retry_after_from_key(res.error().message_key);
        }
        {
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            companion_rpc_result_ = std::move(out);
            companion_rpc_running_.store(false, std::memory_order_release);
        }
        request_shell_event(shell_event::kCompanion);
    });
}

void App::start_cast_forget_tv(const std::string &tv_id) {
    if (!companion_sender_enabled() || tv_id.empty()) return;
    const CompanionRpcDispatch disp = schedule_or_preempt_companion_rpc(
        CompanionRpcKind::ForgetTv, [this, tv_id] { start_cast_forget_tv(tv_id); });
    if (disp == CompanionRpcDispatch::Busy) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        cast_modal_.scanning = false;
        cast_modal_.busy = true;
        cast_modal_.error.clear();
        sync_cast_modal_anim_atomic_locked();
        mark_ui_dirty();
        mark_stream_dirty();
    }
    if (disp == CompanionRpcDispatch::QueuedAfterScan) return;
    if (companion_rpc_thread_.joinable()) companion_rpc_thread_.join();

    const uint32_t gen = companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    companion_rpc_cancel_.store(false, std::memory_order_release);
    companion_rpc_active_kind_.store(static_cast<uint8_t>(CompanionRpcKind::ForgetTv),
                                     std::memory_order_release);
    companion_rpc_running_.store(true, std::memory_order_release);
    companion_rpc_done_.store(false, std::memory_order_release);
    companion_rpc_thread_ = std::thread([this, gen, tv_id] {
        ThreadDoneGuard done{companion_rpc_done_};
        auto cancelled = [this] { return companion_rpc_cancel_.load(std::memory_order_acquire); };
        CompanionRpcResult out;
        out.kind = CompanionRpcKind::ForgetTv;
        out.gen = gen;
        out.tv_id = tv_id;
        (void)companion_->send_unpair(tv_id, 2000, cancelled);
        {
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            companion_rpc_result_ = std::move(out);
            companion_rpc_running_.store(false, std::memory_order_release);
        }
        request_shell_event(shell_event::kCompanion);
    });
}

void App::start_controller_bind(const std::string &tv_id, const std::string &tv_label) {
    if (!companion_sender_enabled() || tv_id.empty()) return;
    const CompanionRpcDispatch disp = schedule_or_preempt_companion_rpc(
        CompanionRpcKind::ControllerBind,
        [this, tv_id, tv_label] { start_controller_bind(tv_id, tv_label); });
    if (disp == CompanionRpcDispatch::Busy) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_auto_reconnect_locked(true);
        cast_modal_.scanning = false;
        cast_modal_.busy = true;
        cast_modal_.error.clear();
        cast_modal_.busy_message = i18n::tr("Connecting controller...");
        sync_cast_modal_anim_atomic_locked();
        mark_ui_dirty();
        mark_stream_dirty();
    }
    if (disp == CompanionRpcDispatch::QueuedAfterScan) return;
    if (companion_rpc_thread_.joinable()) companion_rpc_thread_.join();

    const uint32_t gen = companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    companion_rpc_cancel_.store(false, std::memory_order_release);
    companion_rpc_active_kind_.store(static_cast<uint8_t>(CompanionRpcKind::ControllerBind),
                                     std::memory_order_release);
    companion_rpc_running_.store(true, std::memory_order_release);
    companion_rpc_done_.store(false, std::memory_order_release);
    companion_rpc_thread_ = std::thread([this, gen, tv_id, tv_label] {
        ThreadDoneGuard done{companion_rpc_done_};
        auto cancelled = [this] { return companion_rpc_cancel_.load(std::memory_order_acquire); };
        CompanionRpcResult out;
        out.kind = CompanionRpcKind::ControllerBind;
        out.gen = gen;
        out.tv_id = tv_id;
        out.tv_label = tv_label;
        auto res = companion_->bind_controller(tv_id, 3000, cancelled);
        if (!res) {
            out.transport_ok = false;
            out.error_code = res.error().code;
        } else {
            // If the user cancelled/closed/backgrounded right as TV accepted the bind, immediately
            // release the remote bind off-UI rather than waiting for the 5 s TV auto-unbind timer.
            const bool stale =
                gen != companion_rpc_gen_.load(std::memory_order_acquire) || cancelled();
            if (stale && res->bind_id != 0u &&
                !companion_rpc_shutdown_.load(std::memory_order_acquire)) {
                auto fast_stop = [this] {
                    return companion_rpc_shutdown_.load(std::memory_order_acquire);
                };
                (void)companion_->unbind_controller(tv_id, res->bind_id, 500, fast_stop);
            }
            out.controller_bind_reply = *res;
            if (!res->tv_label.empty()) out.tv_label = res->tv_label;
        }
        {
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            companion_rpc_result_ = std::move(out);
            companion_rpc_running_.store(false, std::memory_order_release);
        }
        request_shell_event(shell_event::kCompanion);
    });
}

void App::start_controller_unbind_async(const std::string &tv_id, uint32_t bind_id) {
    if (!companion_sender_enabled() || tv_id.empty() || bind_id == 0u) return;
    {
        std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
        if (companion_rpc_running_.load(std::memory_order_acquire)) return;
        companion_rpc_cancel_.store(false, std::memory_order_release);
        companion_rpc_active_kind_.store(static_cast<uint8_t>(CompanionRpcKind::ControllerUnbind),
                                         std::memory_order_release);
        companion_rpc_running_.store(true, std::memory_order_release);
    }
    if (companion_rpc_thread_.joinable()) companion_rpc_thread_.join();
    companion_rpc_done_.store(false, std::memory_order_release);
    companion_rpc_thread_ = std::thread([this, tv_id, bind_id] {
        ThreadDoneGuard done{companion_rpc_done_};
        auto cancelled = [this] {
            return companion_rpc_cancel_.load(std::memory_order_acquire) ||
                   companion_rpc_shutdown_.load(std::memory_order_acquire);
        };
        (void)companion_->unbind_controller(tv_id, bind_id, 1500, cancelled);
        {
            std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
            companion_rpc_running_.store(false, std::memory_order_release);
        }
        request_shell_event(shell_event::kCompanion);
    });
}

void App::exit_companion_controller(bool send_tcp_unbind, bool return_to_home) {
    companion::CompanionControllerExitPlan plan;
    {
        std::lock_guard<std::mutex> lock(m_);
        plan = companion_ctrl_.exit(send_tcp_unbind);
        companion_controller_active_.store(false, std::memory_order_release);
        companion_controller_confirm_open_.store(false, std::memory_order_release);
        if (return_to_home && screen_ == Screen::CompanionController) {
            screen_ = Screen::Home;
            normalize_shell_focus_locked();
            mark_ui_dirty();
        }
    }
    if (companion_ && (plan.send_fast_unbind || companion_->controller_sender_active())) {
        companion_->stop_controller_sender(/*send_fast_unbind=*/true);
    }
    if (plan.was_active && companion_controller_change_cb_) {
        companion_controller_change_cb_(false);
    }
    if (plan.send_tcp_unbind) {
        start_controller_unbind_async(plan.tv_id, plan.bind_id);
    }
    if (plan.was_active) {
        if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
        wake_ui();
    }
}

void App::companion_controller_key(UiAction k) {
    companion::CompanionControllerAction act = companion::CompanionControllerAction::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool was_confirm = companion_ctrl_.confirm_open;
        act = companion_ctrl_.handle_action(k);
        if (was_confirm && !companion_ctrl_.confirm_open) {
            controller_confirm_closed_at_seq_.store(
                controller_non_confirm_present_seq_.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        companion_controller_confirm_open_.store(companion_ctrl_.confirm_open,
                                                 std::memory_order_release);
        mark_ui_dirty();
    }
    if (act == companion::CompanionControllerAction::DisconnectConfirmed) {
        exit_companion_controller(/*send_tcp_unbind=*/true, /*return_to_home=*/true);
    }
}

bool App::companion_controller_pointer(int hit_id) {
    using namespace screens::hit;
    companion::CompanionControllerAction act = companion::CompanionControllerAction::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (companion_ctrl_.confirm_open) {
            const bool was_confirm = true;
            if (hit_id == kDialogConfirm) {
                act = companion_ctrl_.handle_confirm_choice(true);
            } else if (hit_id == kDialogCancel || hit_id == kCastModalDismiss) {
                act = companion_ctrl_.handle_confirm_choice(false);
            }
            if (was_confirm && !companion_ctrl_.confirm_open) {
                controller_confirm_closed_at_seq_.store(
                    controller_non_confirm_present_seq_.load(std::memory_order_acquire),
                    std::memory_order_release);
            }
        } else if (hit_id == kCompanionControllerDisconnect) {
            act = companion_ctrl_.open_confirm();
        }
        companion_controller_confirm_open_.store(companion_ctrl_.confirm_open,
                                                 std::memory_order_release);
        mark_ui_dirty();
    }
    if (act == companion::CompanionControllerAction::DisconnectConfirmed) {
        exit_companion_controller(/*send_tcp_unbind=*/true, /*return_to_home=*/true);
    }
    return true;
}

void App::poll_companion_rpc() {
    if (companion_rpc_done_.load(std::memory_order_acquire) && companion_rpc_thread_.joinable()) {
        companion_rpc_thread_.join();
    }
    std::optional<CompanionRpcResult> res;
    std::optional<companion::ApprovalPendingInfo> approval_pending;
    uint32_t approval_pending_gen = 0;
    uint32_t current_gen = 0;
    std::function<void()> next_rpc;
    {
        std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
        current_gen = companion_rpc_gen_.load(std::memory_order_acquire);
        if (companion_approval_pending_.has_value()) {
            approval_pending = std::move(companion_approval_pending_);
            approval_pending_gen = companion_approval_pending_gen_;
            companion_approval_pending_.reset();
        }
        if (companion_rpc_result_.has_value()) {
            res = std::move(companion_rpc_result_);
            companion_rpc_result_.reset();
        }
        if (!companion_rpc_running_.load(std::memory_order_acquire) && pending_companion_rpc_) {
            next_rpc = std::move(pending_companion_rpc_);
            pending_companion_rpc_ = nullptr;
        }
    }
    if (approval_pending.has_value() && approval_pending_gen == current_gen) {
        std::lock_guard<std::mutex> lock(m_);
        if (cast_modal_.open && cast_modal_.view == screens::CastModalView::WaitingApproval) {
            cast_modal_.approval_code = approval_pending->match_code;
            if (!approval_pending->tv_label.empty()) {
                cast_modal_.target_label = approval_pending->tv_label;
            }
            cast_modal_.approval_expires_in_s = approval_pending->expires_in_s;
            mark_ui_dirty();
            mark_stream_dirty();
        }
    }
    if (res.has_value() && res->gen == current_gen) {
        switch (res->kind) {
            case CompanionRpcKind::Discover: {
                std::lock_guard<std::mutex> lock(m_);
                last_discovered_tvs_ = std::move(res->discovered);
                cast_modal_.scanning = false;
                sync_cast_modal_peers_locked();
                sync_cast_modal_anim_atomic_locked();
                refresh_settings_rows();
                mark_ui_dirty();
                mark_stream_dirty();
                break;
            }
            case CompanionRpcKind::Pair:
            case CompanionRpcKind::ApprovalPair: {
                std::lock_guard<std::mutex> lock(m_);
                cast_modal_.busy = false;
                cast_modal_.busy_message.clear();
                if (res->paired_tv.has_value()) {
                    const std::string lbl = res->paired_tv->label;
                    cast_modal_.view = screens::CastModalView::Picker;
                    cast_modal_.error.clear();
                    cast_modal_.pin_input.clear();
                    cast_modal_.approval_code.clear();
                    sync_cast_modal_peers_locked();
                    refresh_settings_rows();
                    toasts_.push("companion_pair", i18n::tr_replace("Paired with {tv}", "{tv}", lbl),
                                 clock_.monotonic_ms(), 4000);
                    cast_modal_.busy_message =
                        i18n::tr_replace("Paired with {tv}", "{tv}", lbl);
                } else if (res->kind == CompanionRpcKind::ApprovalPair &&
                           res->error_code == "cancelled") {
                    cast_modal_.approval_code.clear();
                } else {
                    const bool is_approval = (res->kind == CompanionRpcKind::ApprovalPair);
                    cast_modal_.error =
                        localize_error_code(res->error_code, res->retry_after_s, is_approval);
                    if (is_approval) {
                        cast_modal_.approval_code.clear();
                        cast_modal_.approval_focus = 1;  // Highlight [Enter PIN instead] fallback.
                    }
                }
                sync_cast_modal_anim_atomic_locked();
                mark_ui_dirty();
                mark_stream_dirty();
                break;
            }
            case CompanionRpcKind::ControllerBind: {
                bool apply_bind = false;
                bool had_stream = false;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    apply_bind = companion::should_apply_controller_bind_result(
                        res->gen, current_gen, app_backgrounded_, cast_modal_.open);
                    if (!apply_bind) {
                        cast_modal_.busy = false;
                        cast_modal_.busy_message.clear();
                        sync_cast_modal_anim_atomic_locked();
                    } else if (!res->transport_ok) {
                        cast_modal_.busy = false;
                        cast_modal_.busy_message.clear();
                        cast_modal_.error = localize_controller_bind_error(res->error_code);
                        sync_cast_modal_anim_atomic_locked();
                        mark_ui_dirty();
                        mark_stream_dirty();
                        apply_bind = false;
                    } else {
                        had_stream = (stream_ != nullptr || session_use_case_.active());
                    }
                }
                if (apply_bind && companion_) {
                    if (had_stream) stop_stream();
                    if (cloudgame_on_) {
                        window_.set_gamepad_exclusive(false);
                        cloudgame_on_ = false;
                    }
                    const bool sender_ok =
                        companion_->start_controller_sender(res->tv_id, res->controller_bind_reply);
                    if (!sender_ok) {
                        {
                            std::lock_guard<std::mutex> lock(m_);
                            cast_modal_.busy = false;
                            cast_modal_.busy_message.clear();
                            cast_modal_.error = i18n::tr("Couldn't connect controller");
                            sync_cast_modal_anim_atomic_locked();
                            mark_ui_dirty();
                            mark_stream_dirty();
                        }
                        if (res->controller_bind_reply.bind_id != 0u) {
                            start_controller_unbind_async(res->tv_id,
                                                          res->controller_bind_reply.bind_id);
                        }
                    } else {
                        {
                            std::lock_guard<std::mutex> lock(m_);
                            cast_modal_.open = false;
                            cast_modal_.busy = false;
                            cast_modal_.scanning = false;
                            cast_modal_.error.clear();
                            cast_modal_.busy_message.clear();
                            cast_modal_open_atomic_.store(false, std::memory_order_release);
                            cast_modal_animating_atomic_.store(false, std::memory_order_release);
                            if (menu_open_) set_menu_open(false);
                            companion_ctrl_.enter(res->tv_id, res->tv_label,
                                                  res->controller_bind_reply.bind_id);
                            screen_ = Screen::CompanionController;
                            streaming_screen_.store(false, std::memory_order_release);
                            companion_controller_active_.store(true, std::memory_order_release);
                            companion_controller_confirm_open_.store(false,
                                                                     std::memory_order_release);
                            refresh_input_live_locked();
                            mark_ui_dirty();
                        }
                        if (companion_controller_change_cb_) companion_controller_change_cb_(true);
                        refresh_background_gate();
                        wake_ui();
                    }
                }
                break;
            }
            case CompanionRpcKind::ControllerUnbind:
                break;
            case CompanionRpcKind::ForgetTv: {
                std::lock_guard<std::mutex> lock(m_);
                cast_modal_.busy = false;
                cast_modal_.busy_message.clear();
                sync_cast_modal_peers_locked();
                sync_cast_modal_anim_atomic_locked();
                refresh_settings_rows();
                mark_ui_dirty();
                mark_stream_dirty();
                break;
            }
        }
    }
    if (next_rpc) next_rpc();
}

// ---- Phone Controller Modal Input & Pointer Routing ----------------------------------------

bool App::handle_cast_modal_text_key(const SDL_KeyboardEvent &k) {
    std::string host_submit;
    uint16_t port_submit = companion::kDefaultPort;
    std::string pin_submit;
    bool submit = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!cast_modal_.open) return false;
        if (cast_modal_.view != screens::CastModalView::PinEntry &&
            cast_modal_.view != screens::CastModalView::ManualIp) {
            return false;
        }
        const SDL_Keycode sym = k.keysym.sym;
        const bool shift = (k.keysym.mod & KMOD_SHIFT) != 0;
        bool do_back = false;
        bool do_submit = false;
        if (sym >= SDLK_0 && sym <= SDLK_9) {
            const int digit = static_cast<int>(sym - SDLK_0);
            apply_keypad_press(cast_modal_, digit == 0 ? 10 : (digit - 1), do_back, do_submit);
        } else if (sym >= SDLK_KP_1 && sym <= SDLK_KP_9) {
            apply_keypad_press(cast_modal_, static_cast<int>(sym - SDLK_KP_1), do_back, do_submit);
        } else if (sym == SDLK_KP_0) {
            apply_keypad_press(cast_modal_, 10, do_back, do_submit);
        } else if (sym == SDLK_PERIOD || sym == SDLK_KP_PERIOD) {
            if (cast_modal_.view == screens::CastModalView::ManualIp && cast_modal_.editing_host) {
                apply_keypad_press(cast_modal_, 9, do_back, do_submit);
            }
        } else if (sym == SDLK_COLON || (sym == SDLK_SEMICOLON && shift)) {
            if (cast_modal_.view == screens::CastModalView::ManualIp && cast_modal_.editing_host) {
                apply_keypad_press(cast_modal_, 12, do_back, do_submit);
            }
        } else if (sym == SDLK_BACKSPACE) {
            apply_keypad_press(cast_modal_, 11, do_back, do_submit);
        } else if (sym == SDLK_TAB && cast_modal_.view == screens::CastModalView::ManualIp) {
            cast_modal_.editing_host = !cast_modal_.editing_host;
        } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
            if (cast_modal_.view == screens::CastModalView::ManualIp && cast_modal_.editing_host) {
                cast_modal_.editing_host = false;
            } else {
                submit = true;
            }
        } else {
            return false;
        }
        if (submit) {
            if (!companion::parse_manual_host_port(cast_modal_.host_input, host_submit, port_submit) ||
                !companion::is_valid_pin(cast_modal_.pin_input)) {
                cast_modal_.error = i18n::tr("Enter a valid IPv4 address and 6-digit PIN");
                submit = false;
            } else {
                pin_submit = cast_modal_.pin_input;
            }
        }
        mark_ui_dirty();
        mark_stream_dirty();
    }
    if (submit) start_cast_pair(host_submit, port_submit, pin_submit);
    return true;
}

bool App::cast_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (!cast_modal_.open) return false;
    if (cast_modal_.view == screens::CastModalView::WaitingApproval) {
        const ui::LayoutMode mode = ui_.layout_mode();
        const bool portrait =
            (mode == ui::LayoutMode::PhonePortrait || mode == ui::LayoutMode::TabletPortrait);
        auto cancel_approval_wait = [&]() {
            {
                std::lock_guard<std::mutex> rlock(companion_rpc_mutex_);
                const bool running = companion_rpc_running_.load(std::memory_order_acquire);
                const auto active_op = static_cast<CompanionRpcKind>(
                    companion_rpc_active_kind_.load(std::memory_order_acquire));
                const bool has_res = companion_rpc_result_.has_value();
                const CompanionRpcKind queued_op =
                    has_res ? companion_rpc_result_->kind : CompanionRpcKind::Discover;
                const auto plan =
                    companion::plan_cancel_approval_wait(running, active_op, has_res, queued_op);
                if (plan.bump_generation)
                    companion_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
                if (plan.set_cancel_flag)
                    companion_rpc_cancel_.store(true, std::memory_order_release);
                if (plan.clear_pending_continuation) pending_companion_rpc_ = nullptr;
                if (plan.clear_approval_pending) companion_approval_pending_.reset();
                if (plan.clear_queued_result) companion_rpc_result_.reset();
            }
            cast_modal_.busy = false;
            cast_modal_.approval_code.clear();
            cast_modal_.error.clear();
            sync_cast_modal_anim_atomic_locked();
        };
        if (k == UiAction::Back || k == UiAction::Exit) {
            cancel_approval_wait();
            cast_modal_.view = screens::CastModalView::Picker;
        } else if (k == UiAction::Confirm) {
            const int f = cast_modal_.approval_focus;
            cancel_approval_wait();
            if (f == 1) {
                cast_modal_.view = screens::CastModalView::PinEntry;
                cast_modal_.pin_input.clear();
                cast_modal_.editing_host = false;
                cast_modal_.key_focus = 0;
            } else {
                cast_modal_.view = screens::CastModalView::Picker;
            }
        } else {
            cast_modal_.approval_focus =
                application::step_two_button_dialog_focus(cast_modal_.approval_focus, k, portrait);
        }
        mark_ui_dirty();
        mark_stream_dirty();
        return true;
    }

    if (cast_modal_.view == screens::CastModalView::Picker) {
        const int paired_n = static_cast<int>(cast_modal_.paired.size());
        const int disc_n = static_cast<int>(cast_modal_.discovered.size());
        const int footer_base = paired_n + disc_n;
        if (k == UiAction::Back || k == UiAction::Exit) {
            close_cast_modal_locked();
            return true;
        }
        if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left || k == UiAction::Right) {
            const int dx = (k == UiAction::Right) ? 1 : (k == UiAction::Left ? -1 : 0);
            const int dy = (k == UiAction::Down) ? 1 : (k == UiAction::Up ? -1 : 0);
            const ui::CastPickerFocus next = ui::cast_picker_step_focus(
                ui_.layout_mode(), paired_n, disc_n,
                {cast_modal_.focus, cast_modal_.peer_subfocus}, dx, dy);
            cast_modal_.focus = next.focus;
            cast_modal_.peer_subfocus = next.subfocus;
        } else if (k == UiAction::Confirm) {
            if (cast_modal_.focus < paired_n) {
                const auto &peer = cast_modal_.paired[static_cast<size_t>(cast_modal_.focus)];
                const std::string tv_id = peer.tv_id;
                const std::string tv_label = peer.label;
                const int sub = cast_modal_.peer_subfocus;
                lock.unlock();
                if (sub == 0) start_controller_bind(tv_id, tv_label);
                else start_cast_forget_tv(tv_id);
                return true;
            }
            if (cast_modal_.focus < footer_base) {
                const auto d = cast_modal_.discovered[static_cast<size_t>(cast_modal_.focus - paired_n)];
                lock.unlock();
                start_cast_approval_pair(d.tv_id, d.label, d.host, d.tcp_port);
                return true;
            } else if (cast_modal_.focus == footer_base) {
                lock.unlock();
                start_cast_discover();
                return true;
            } else if (cast_modal_.focus == footer_base + 1) {
                cast_modal_.view = screens::CastModalView::ManualIp;
                cast_modal_.target_tv_id.clear();
                cast_modal_.target_label.clear();
                cast_modal_.host_input.clear();
                cast_modal_.pin_input.clear();
                cast_modal_.editing_host = true;
                cast_modal_.key_focus = 0;
                cast_modal_.error.clear();
            } else {
                close_cast_modal_locked();
            }
        }
        mark_ui_dirty();
        mark_stream_dirty();
        return true;
    }

    // View B: PinEntry / ManualIp keypad navigation (3x4 grid + optional [:|Clear] + [Back|Pair]).
    const bool manual = (cast_modal_.view == screens::CastModalView::ManualIp);
    if (k == UiAction::Back || k == UiAction::Exit) {
        cast_modal_.view = screens::CastModalView::Picker;
        cast_modal_.error.clear();
        mark_ui_dirty();
        mark_stream_dirty();
        return true;
    }
    int &kf = cast_modal_.key_focus;
    if (k == UiAction::Left) {
        if (kf >= 0 && kf < 12 && (kf % 3) > 0) kf--;
        else if (kf == 13) kf = 12;
        else if (kf == 15) kf = 14;
    } else if (k == UiAction::Right) {
        if (kf >= 0 && kf < 12 && (kf % 3) < 2) kf++;
        else if (kf == 12) kf = 13;
        else if (kf == 14) kf = 15;
    } else if (k == UiAction::Up) {
        if (kf >= 3 && kf < 12) kf -= 3;
        else if (kf == 12) kf = 9;
        else if (kf == 13) kf = 11;
        else if (kf == 14) kf = manual ? 12 : 9;
        else if (kf == 15) kf = manual ? 13 : 11;
        else if (manual && kf >= 0 && kf < 3) cast_modal_.editing_host = !cast_modal_.editing_host;
    } else if (k == UiAction::Down) {
        if (kf >= 0 && kf < 9) kf += 3;
        else if (kf >= 9 && kf < 12) {
            if (manual) kf = (kf == 11) ? 13 : 12;
            else kf = (kf == 11) ? 15 : 14;
        } else if (kf == 12) {
            kf = 14;
        } else if (kf == 13) {
            kf = 15;
        }
    } else if (k == UiAction::Confirm) {
        bool do_back = false;
        bool do_submit = false;
        apply_keypad_press(cast_modal_, kf, do_back, do_submit);
        if (do_back) {
            cast_modal_.view = screens::CastModalView::Picker;
            cast_modal_.error.clear();
        } else if (do_submit) {
            std::string host;
            uint16_t port = companion::kDefaultPort;
            if (!companion::parse_manual_host_port(cast_modal_.host_input, host, port) ||
                !companion::is_valid_pin(cast_modal_.pin_input)) {
                cast_modal_.error = i18n::tr("Enter a valid IPv4 address and 6-digit PIN");
            } else {
                const std::string pin = cast_modal_.pin_input;
                lock.unlock();
                start_cast_pair(host, port, pin);
                return true;
            }
        }
    }
    mark_ui_dirty();
    mark_stream_dirty();
    return true;
}

bool App::cast_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock) {
    if (!cast_modal_.open) return false;
    using namespace screens::hit;
    if (cast_modal_.view == screens::CastModalView::WaitingApproval) {
        if (hit_id == kCastWaitingCancel) {
            cast_modal_.approval_focus = 0;
            cast_modal_key_locked(UiAction::Back, lock);
        } else if (hit_id == kCastWaitingPinFallback) {
            cast_modal_.approval_focus = 1;
            cast_modal_key_locked(UiAction::Confirm, lock);
        } else if (hit_id == kCastModalClose || hit_id == kCastModalDismiss) {
            close_cast_modal_locked();
        }
        return true;
    }
    if (hit_id == kCastModalClose || hit_id == kCastModalDismiss) {
        close_cast_modal_locked();
        return true;
    }
    if (cast_modal_.view == screens::CastModalView::Picker) {
        const int paired_n = static_cast<int>(cast_modal_.paired.size());
        const int disc_n = static_cast<int>(cast_modal_.discovered.size());
        if (hit_id == kCastModalScan) {
            cast_modal_.focus = paired_n + disc_n;
            lock.unlock();
            start_cast_discover();
            return true;
        }
        if (hit_id == kCastModalManual) {
            cast_modal_.focus = paired_n + disc_n + 1;
            cast_modal_key_locked(UiAction::Confirm, lock);
            return true;
        }
        if (hit_id >= kCastModalPeerControllerBase &&
            hit_id < kCastModalPeerControllerBase + paired_n) {
            const int i = hit_id - kCastModalPeerControllerBase;
            const auto &peer = cast_modal_.paired[static_cast<size_t>(i)];
            cast_modal_.focus = i;
            cast_modal_.peer_subfocus = 0;
            const std::string tv_id = peer.tv_id;
            const std::string tv_label = peer.label;
            lock.unlock();
            start_controller_bind(tv_id, tv_label);
            return true;
        }
        if (hit_id >= kCastModalPeerForgetBase && hit_id < kCastModalPeerForgetBase + paired_n) {
            const int i = hit_id - kCastModalPeerForgetBase;
            cast_modal_.focus = i;
            cast_modal_.peer_subfocus = 1;
            const std::string tv_id = cast_modal_.paired[static_cast<size_t>(i)].tv_id;
            lock.unlock();
            start_cast_forget_tv(tv_id);
            return true;
        }
        if (hit_id >= kCastModalDiscoveredBase && hit_id < kCastModalDiscoveredBase + disc_n) {
            const int i = hit_id - kCastModalDiscoveredBase;
            cast_modal_.focus = paired_n + i;
            cast_modal_key_locked(UiAction::Confirm, lock);
            return true;
        }
        return true;
    }

    // View B pointer hits.
    if (hit_id == kCastModalFieldHost && cast_modal_.view == screens::CastModalView::ManualIp) {
        cast_modal_.editing_host = true;
        mark_ui_dirty();
        mark_stream_dirty();
        return true;
    }
    if (hit_id == kCastModalFieldPin && cast_modal_.view == screens::CastModalView::ManualIp) {
        cast_modal_.editing_host = false;
        mark_ui_dirty();
        mark_stream_dirty();
        return true;
    }
    if (hit_id >= kCastModalKeyBase && hit_id < kCastModalKeyBase + 16) {
        cast_modal_.key_focus = hit_id - kCastModalKeyBase;
        cast_modal_key_locked(UiAction::Confirm, lock);
        return true;
    }
    return true;
}

#else

void App::sync_cast_modal_anim_atomic_locked() {}
void App::sync_cast_modal_peers_locked() {}
void App::open_cast_modal(bool) {}
void App::close_cast_modal_locked() {}
App::CompanionRpcDispatch App::schedule_or_preempt_companion_rpc(CompanionRpcKind,
                                                                 std::function<void()>) {
    return CompanionRpcDispatch::Busy;
}
void App::start_cast_discover() {}
void App::start_cast_pair(const std::string &, uint16_t, const std::string &) {}
void App::start_cast_approval_pair(const std::string &, const std::string &, const std::string &,
                                   uint16_t) {}
void App::start_cast_forget_tv(const std::string &) {}
void App::start_controller_bind(const std::string &, const std::string &) {}
void App::start_controller_unbind_async(const std::string &, uint32_t) {}
void App::exit_companion_controller(bool, bool) {}
void App::companion_controller_key(UiAction) {}
bool App::companion_controller_pointer(int) { return false; }
void App::poll_companion_rpc() {}
bool App::handle_cast_modal_text_key(const SDL_KeyboardEvent &) { return false; }
bool App::cast_modal_key_locked(UiAction, std::unique_lock<std::mutex> &) { return false; }
bool App::cast_modal_pointer_locked(int, std::unique_lock<std::mutex> &) { return false; }

#endif

}  // namespace xs::tv::app_detail
