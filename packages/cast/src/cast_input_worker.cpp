// Route B local LAN UDP WebRTC input peer and Route A/B background input forwarding worker.
#include "google_cast_service.hpp"

#include <rtc/rtc.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "cast_service_internal.hpp"
#include "google_cast_input_wire.hpp"
#include "ports/log_port.hpp"

namespace xs::cast {
namespace {

using json = nlohmann::json;

}  // namespace

// ---- Route B Local LAN UDP Input Peer --------------------------------------------------------

void GoogleCastService::start_local_input_peer(const std::string &session_nonce) {
    close_local_input_peer();
    if (options_.disable_route_b_for_tests) {
        local_input_failed_.store(true, std::memory_order_release);
        LOGI("cast", "Route B local UDP input disabled by test hook; using Cast fallback");
        return;
    }
    try {
        rtc::Configuration cfg;
        cfg.disableAutoNegotiation = true;
        // Intentionally empty iceServers: host-only LAN UDP for 1-3 ms latency without STUN overhead.

        auto pc = std::make_shared<rtc::PeerConnection>(cfg);
        rtc::DataChannelInit dc_init;
        dc_init.reliability.unordered = true;
        dc_init.reliability.maxRetransmits = 0;
        auto dc = pc->createDataChannel("oxc-input", dc_init);

        {
            std::lock_guard<std::mutex> plock(local_peer_mutex_);
            local_input_pc_ = pc;
            local_input_dc_ = dc;
            local_input_gathered_.clear();
            local_input_offer_sent_ = false;
            local_input_offer_sdp_.clear();
            local_input_open_.store(false, std::memory_order_release);
            local_input_failed_.store(false, std::memory_order_release);
        }

        dc->onOpen([this]() {
            local_input_open_.store(true, std::memory_order_release);
            std::lock_guard<std::mutex> lock(mutex_);
            cv_.notify_all();
        });
        dc->onClosed([this]() {
            local_input_open_.store(false, std::memory_order_release);
            local_input_failed_.store(true, std::memory_order_release);
            std::lock_guard<std::mutex> lock(mutex_);
            cv_.notify_all();
        });
        dc->onError([this](std::string) {
            local_input_open_.store(false, std::memory_order_release);
            local_input_failed_.store(true, std::memory_order_release);
            std::lock_guard<std::mutex> lock(mutex_);
            cv_.notify_all();
        });

        pc->onLocalDescription([this](rtc::Description desc) {
            std::lock_guard<std::mutex> plock(local_peer_mutex_);
            local_input_offer_sdp_ = std::string(desc);
        });

        pc->onLocalCandidate([this, session_nonce](rtc::Candidate cand) {
            LocalIceCandidate c;
            c.candidate = cand.candidate();
            c.sdp_mid = cand.mid();
            c.sdp_mline_index = 0;
            bool trickle = false;
            {
                std::lock_guard<std::mutex> plock(local_peer_mutex_);
                if (!local_input_offer_sent_) {
                    if (local_input_gathered_.size() < 32) {
                        local_input_gathered_.push_back(c);
                    }
                } else {
                    trickle = true;
                }
            }
            if (trickle && !stop_requested_.load(std::memory_order_acquire)) {
                json msg = {
                    {"type", "local_input_ice"},
                    {"sessionNonce", session_nonce},
                    {"candidates",
                     json::array({{{"candidate", c.candidate},
                                   {"sdpMid", c.sdp_mid},
                                   {"sdpMLineIndex", c.sdp_mline_index}}})},
                };
                (void)cast_client_.send_app_message(msg.dump());
            }
        });

        pc->onStateChange([this](rtc::PeerConnection::State st) {
            if (st == rtc::PeerConnection::State::Failed ||
                st == rtc::PeerConnection::State::Closed ||
                st == rtc::PeerConnection::State::Disconnected) {
                local_input_open_.store(false, std::memory_order_release);
                local_input_failed_.store(true, std::memory_order_release);
                std::lock_guard<std::mutex> lock(mutex_);
                cv_.notify_all();
            }
        });

        pc->setLocalDescription(rtc::Description::Type::Offer);
    } catch (const std::exception &e) {
        LOGW("cast", "Failed to create local input WebRTC peer: %s; falling back to Cast JSON",
             e.what());
        local_input_failed_.store(true, std::memory_order_release);
        close_local_input_peer();
    }
}

void GoogleCastService::close_local_input_peer() {
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::DataChannel> dc;
    {
        std::lock_guard<std::mutex> plock(local_peer_mutex_);
        dc = std::move(local_input_dc_);
        pc = std::move(local_input_pc_);
        local_input_gathered_.clear();
        local_input_offer_sent_ = false;
        local_input_offer_sdp_.clear();
        local_input_open_.store(false, std::memory_order_release);
    }
    if (dc) {
        try {
            dc->resetCallbacks();
            dc->close();
        } catch (...) {
        }
    }
    if (pc) {
        try {
            pc->resetCallbacks();
            pc->close();
        } catch (...) {
        }
    }
}

// ---- Background Input & Route B Trickle-ICE Loop ---------------------------------------------

void GoogleCastService::session_worker_loop(ActiveSessionContext ctx) {
    const int64_t session_start_ms = detail::steady_now_ms();
    int64_t last_input_sent_ms = 0;
    int64_t last_route_a_motion_ms = 0;
    uint32_t input_seq = 1;
    uint32_t last_pad_gen = 0;
    uint32_t last_urgent_gen = 0;
    GamepadState last_sent_state{};
    bool has_sent_input = false;
    bool local_answer_applied = false;
    bool local_offer_dispatched = options_.disable_route_b_for_tests;
    CastInputRoute active_route =
        options_.disable_route_b_for_tests ? CastInputRoute::CastFallback : CastInputRoute::LocalUdp;
    bool route_logged = false;

    const std::string device_name = ctx.request.device.friendly_name.empty()
                                        ? ctx.request.device.model_name
                                        : ctx.request.device.friendly_name;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        worker_loop_iterations_.fetch_add(1u, std::memory_order_release);
        const int64_t now = detail::steady_now_ms();

        // 1. Check remote disconnect or fatal receiver error.
        bool ended = false;
        CastError end_err;
        std::string local_ans_sdp;
        std::vector<LocalIceCandidate> local_ans_ice;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!remote_error_detail_.empty()) {
                ended = true;
                end_err = detail::make_cast_error(CastErrorCode::SessionFailed, remote_error_detail_);
            } else if (remote_disconnected_) {
                ended = true;
                end_err = detail::make_cast_error(CastErrorCode::Disconnected, remote_disconnect_reason_);
            }
            if (local_input_answer_received_ && !local_answer_applied) {
                local_ans_sdp = local_input_answer_sdp_;
                local_answer_applied = true;
            }
            if (local_answer_applied && !local_input_remote_ice_.empty()) {
                local_ans_ice.swap(local_input_remote_ice_);
            }
        }
        if (ended) {
            const std::string safe_reason = detail::sanitize_cast_log_text(end_err.detail);
            LOGI("cast", "Google Cast session ended remotely: %s", safe_reason.c_str());
            cleanup_remote_ended_session();
            set_status_and_notify(CastSessionState::Error, active_route, device_name,
                                  ctx.request.title, 0, end_err);
            break;
        }

        // 2. Dispatch Route B local_input_offer once SDP is ready and initial host candidates gathered.
        if (!local_offer_dispatched && (now - session_start_ms) >= detail::kRouteBOfferGatherMs) {
            std::string offer_sdp;
            std::vector<LocalIceCandidate> gathered;
            {
                std::lock_guard<std::mutex> plock(local_peer_mutex_);
                if (!local_input_offer_sdp_.empty()) {
                    offer_sdp = local_input_offer_sdp_;
                    gathered = local_input_gathered_;
                    local_input_offer_sent_ = true;
                    local_offer_dispatched = true;
                }
            }
            if (!offer_sdp.empty()) {
                json cands_json = json::array();
                for (const auto &c : gathered) {
                    cands_json.push_back({{"candidate", c.candidate},
                                          {"sdpMid", c.sdp_mid},
                                          {"sdpMLineIndex", c.sdp_mline_index}});
                }
                json offer_msg = {
                    {"type", "local_input_offer"},
                    {"sessionNonce", ctx.session_nonce},
                    {"sdp", offer_sdp},
                    {"candidates", std::move(cands_json)},
                };
                (void)cast_client_.send_app_message(offer_msg.dump());
            }
        }

        // 3. Apply Route B local_input_answer & ICE candidates to local_input_pc_.
        if (!local_ans_sdp.empty() || !local_ans_ice.empty()) {
            std::shared_ptr<rtc::PeerConnection> pc;
            {
                std::lock_guard<std::mutex> plock(local_peer_mutex_);
                pc = local_input_pc_;
            }
            if (pc) {
                try {
                    if (!local_ans_sdp.empty()) {
                        pc->setRemoteDescription(
                            rtc::Description(local_ans_sdp, rtc::Description::Type::Answer));
                    }
                    for (const auto &c : local_ans_ice) {
                        if (!c.candidate.empty()) {
                            pc->addRemoteCandidate(
                                rtc::Candidate(c.candidate, c.sdp_mid.empty() ? "0" : c.sdp_mid));
                        }
                    }
                } catch (const std::exception &e) {
                    LOGW("cast", "Route B local input answer/ICE error: %s", e.what());
                    local_input_failed_.store(true, std::memory_order_release);
                }
            }
        }

        // 4. Determine active input route (Route B LocalUdp vs automatic Route A CastFallback).
        const bool route_b_open = local_input_open_.load(std::memory_order_acquire);
        const bool route_b_timed_out =
            !route_b_open &&
            (local_input_failed_.load(std::memory_order_acquire) ||
             (now - session_start_ms) >= std::max(250, ctx.config.local_input_timeout_ms));

        CastInputRoute desired_route = active_route;
        if (route_b_open) {
            desired_route = CastInputRoute::LocalUdp;
        } else if (route_b_timed_out) {
            desired_route = CastInputRoute::CastFallback;
        }
        if (!route_logged && (route_b_open || route_b_timed_out)) {
            route_logged = true;
            active_route = desired_route;
            LOGI("cast", "Google Cast input route active: %s", cast_input_route_name(active_route));
            CastSessionStatus snap;
            StatusCallback cb;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.input_route = active_route;
                snap = status_;
                cb = status_cb_;
            }
            if (cb) cb(snap);
        } else if (desired_route != active_route) {
            active_route = desired_route;
            LOGW("cast", "Google Cast input route switched to: %s",
                 cast_input_route_name(active_route));
            CastSessionStatus snap;
            StatusCallback cb;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.input_route = active_route;
                snap = status_;
                cb = status_cb_;
            }
            if (cb) cb(snap);
        }

        // 5. Send gamepad input over active route (Route B 20-byte LE UDP or Route A Cast JSON).
        const uint32_t cur_gen = pad_snapshot_.generation();
        const uint32_t cur_urg = pad_snapshot_.urgent_generation();
        const bool pad_dirty = (cur_gen != last_pad_gen) || !has_sent_input;
        const bool keepalive_due =
            !has_sent_input || (now - last_input_sent_ms) >= detail::kInputKeepaliveMs;

        bool route_ready = false;
        bool cooldown_gated = false;
        bool backpressure_gated = false;
        int wait_ms = detail::kInputTickMs;

        if (route_b_open) {
            route_ready = true;
            if (pad_dirty || keepalive_due) {
                bool req_kf = false;
                const GamepadState st = pad_snapshot_.peek(req_kf);
                CastInputPacket pkt;
                pkt.seq = input_seq++;
                pkt.state = st;
                pkt.flags = 0;
                if (!pad_dirty && keepalive_due) pkt.flags |= kCastInputFlagKeepalive;
                if (req_kf) pkt.flags |= kCastInputFlagKeyframe;
                const auto wire = encode_cast_input_binary(pkt);

                std::shared_ptr<rtc::DataChannel> dc;
                {
                    std::lock_guard<std::mutex> plock(local_peer_mutex_);
                    dc = local_input_dc_;
                }
                if (dc && dc->isOpen()) {
                    try {
                        dc->send(reinterpret_cast<const std::byte *>(wire.data()), wire.size());
                        last_pad_gen = cur_gen;
                        last_urgent_gen = cur_urg;
                        if (req_kf) pad_snapshot_.clear_keyframe();
                        last_sent_state = st;
                        has_sent_input = true;
                        last_input_sent_ms = now;
                    } catch (...) {
                        local_input_open_.store(false, std::memory_order_release);
                        local_input_failed_.store(true, std::memory_order_release);
                        backpressure_gated = true;
                    }
                } else {
                    backpressure_gated = true;
                }
            }
        } else if (active_route == CastInputRoute::CastFallback && route_logged) {
            route_ready = true;
            if (pad_dirty || keepalive_due) {
                bool req_kf = false;
                const GamepadState st = pad_snapshot_.peek(req_kf);
                const bool buttons_changed = !has_sent_input || (st.buttons != last_sent_state.buttons);
                const int64_t motion_elapsed = now - last_route_a_motion_ms;
                const bool motion_allowed =
                    buttons_changed || req_kf || keepalive_due ||
                    motion_elapsed >= detail::kRouteAMotionIntervalMs;
                if (motion_allowed) {
                    CastInputPacket pkt;
                    pkt.seq = input_seq++;
                    pkt.state = st;
                    pkt.flags = 0;
                    if (!pad_dirty && keepalive_due) pkt.flags |= kCastInputFlagKeepalive;
                    if (req_kf) pkt.flags |= kCastInputFlagKeyframe;
                    const std::string payload = encode_cast_input_json(pkt);
                    if (cast_client_.send_app_message(payload)) {
                        last_pad_gen = cur_gen;
                        last_urgent_gen = cur_urg;
                        if (req_kf) pad_snapshot_.clear_keyframe();
                        last_sent_state = st;
                        has_sent_input = true;
                        last_input_sent_ms = now;
                        if (!buttons_changed) last_route_a_motion_ms = now;
                    } else {
                        backpressure_gated = true;
                    }
                } else {
                    cooldown_gated = true;
                    const int64_t rem =
                        std::max<int64_t>(1, detail::kRouteAMotionIntervalMs - motion_elapsed);
                    wait_ms = static_cast<int>(std::min<int64_t>(detail::kInputTickMs, rem));
                }
            }
        }

        const bool allow_motion_wake = route_ready && !cooldown_gated && !backpressure_gated;
        const bool allow_urgent_wake = route_ready && !backpressure_gated;

        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(
            lock, std::chrono::milliseconds(wait_ms),
            [this, last_pad_gen, last_urgent_gen, local_answer_applied, allow_motion_wake,
             allow_urgent_wake, route_b_open, route_logged]() {
                if (stop_requested_.load(std::memory_order_acquire) ||
                    remote_disconnected_ || !remote_error_detail_.empty() ||
                    (!local_answer_applied && local_input_answer_received_) ||
                    (local_answer_applied && !local_input_remote_ice_.empty())) {
                    return true;
                }
                if ((!route_logged && (local_input_open_.load(std::memory_order_acquire) ||
                                       local_input_failed_.load(std::memory_order_acquire))) ||
                    (route_logged && !route_b_open &&
                     local_input_open_.load(std::memory_order_acquire))) {
                    return true;
                }
                if (allow_motion_wake && pad_snapshot_.generation() != last_pad_gen) {
                    return true;
                }
                if (allow_urgent_wake && pad_snapshot_.urgent_generation() != last_urgent_gen) {
                    return true;
                }
                return false;
            });
    }
}

void GoogleCastService::send_input(const GamepadState &state, bool request_keyframe) {
    if (!active_.load(std::memory_order_acquire)) return;
    pad_snapshot_.store(state, request_keyframe);
    // Synchronize notification with mutex_ so wakeups cannot be lost before cv_.wait_for sleeps.
    std::lock_guard<std::mutex> lock(mutex_);
    cv_.notify_one();
}

}  // namespace xs::cast
